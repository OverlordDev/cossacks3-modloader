# Обязательные анимации юнитов

Список клипов, которые ждёт логика юнита игры. Если у вашего юнита `from = "<родитель>"`, модлоадер требует от него ровно
этот набор имён: чего нет в вашей модели, он достраивает (правила — `CHARACTERS.md`, «Что делает модлоадер с вашими клипами»);
что вы дали сами, идёт как есть. Минимум для своей модели — четыре клипа: `walk`, `idle`, `attack`, `death`.

Файл создан скриптом `python tools/gen_unit_anims.py` по файлам игры (юнитов: 139, разных наборов клипов: 37).

Как читать имена: `walk*` — ходьба, `idle*` — стойка, `attack*` — удар/выстрел (`before`/`after` — первая и вторая часть удара),
`death*` — смерть, `prepare*`/`unprepare*`/`trans*` — переходы между состояниями. Что именно делает каждый переход в бою, игра не
документирует: значение выведено по именам. Для таких имён модлоадер берёт кадры стойки.

## Наборы клипов

Юниты с одинаковым списком сгруппированы. Номер набора — только для навигации.

### Набор 1 — 13 юнит(ов), клипов: 17

Клипы: `walk`, `walk0`, `walkprepare0`, `walkunprepare0`, `attack1`, `idle`, `idle0`, `idle1`, `prepare0`, `unprepare0`, `prepare1`, `unprepare1`, `trans01`, `trans10`, `death`, `death1`, `death0`

Юниты: `chasseur`, `gauduk`, `highlander`, `jagerpor`, `jagerswi`, `jannisary`, `musketeer`, `musketeernet`, `musketeerpol`, `musketeersco`, `pandur`, `pandurhun`, `serdiuk`

### Набор 2 — 11 юнит(ов), клипов: 3

Клипы: `idle`, `walk`, `attack0`

Юниты: `framegun`, `framegun_wheel_left`, `framegun_wheel_right`, `howitzer`, `howitzer_wheel_left`, `howitzer_wheel_right`, `mortar`, `mortar_wheel_left`, `mortar_wheel_left_rear`, `mortar_wheel_right`, `mortar_wheel_right_rear`

### Набор 3 — 9 юнит(ов), клипов: 8

Клипы: `idle`, `idle0`, `walk`, `death`, `attack0`, `prepare0`, `unprepare0`, `idle_rest`

Юниты: `cossackdon`, `cossackregister`, `cuirassier`, `guardcavalrysax`, `hetman`, `lancersco`, `reiterswe`, `sipahi`, `vityaz`

### Набор 4 — 9 юнит(ов), клипов: 4

Клипы: `idle`, `walk`, `death`, `attack0`

Юниты: `battleship`, `chaika`, `ferry`, `fishboat`, `frigate`, `galley`, `xebec`, `yacht`, `yachttur`

### Набор 5 — 9 юнит(ов), клипов: 10

Клипы: `walk`, `attack0`, `walk0`, `death`, `prepare0`, `walkprepare0`, `walkunprepare0`, `unprepare0`, `idle`, `idle0`

Юниты: `pikeman`, `pikeman18swe`, `pikemanpol`, `pikemanpor`, `pikemanrus`, `pikemansco`, `pikemanspa`, `pikemanswi`, `pikemantur`

### Набор 6 — 8 юнит(ов), клипов: 9

Клипы: `idle`, `idle0`, `idle_rest`, `walk`, `death`, `attack0`, `prepare0`, `unprepare0`, `death0`

Юниты: `dragoon18`, `dragoon18dip`, `dragoon18net`, `dragoon18pie`, `dragoonpol`, `kingmusketeer`, `lightcavalry`, `lightcavalrydip`

### Набор 7 — 8 юнит(ов), клипов: 30

Клипы: `walk`, `walk0`, `walk2`, `walkprepare0`, `walkunprepare0`, `attack1`, `attack0`, `idle`, `idle0`, `idle1`, `prepare0`, `unprepare0`, `prepare1`, `unprepare1`, `trans01`, `trans10`, `death`, `death1`, `death0`, `idle2`, `attack2`, `prepare2`, `unprepare2`, `trans02`, `trans12`, `trans20`, `trans21`, `death2`, `attack2before`, `attack2after`

Юниты: `grenadier`, `grenadierbav`, `grenadierden`, `grenadierdip`, `grenadierhun`, `grenadierpru`, `grenadiersax`, `musketeer18den`

### Набор 8 — 7 юнит(ов), клипов: 18

Клипы: `idle`, `idle0`, `walk`, `death`, `attack0`, `workfood`, `workwood`, `workstone`, `idlefood`, `idlewood`, `idlestone`, `walkfood`, `walkwood`, `walkstone`, `construct`, `reaction`, `prepare0`, `unprepare0`

Юниты: `peaaus`, `peaeng`, `peapol`, `pearus`, `peasco`, `peatur`, `peaukr`

### Набор 9 — 6 юнит(ов), клипов: 7

Клипы: `idle`, `idle0`, `walk`, `death`, `attack0`, `prepare0`, `unprepare0`

Юниты: `lightinfantry`, `lightinfantrydip`, `mullah`, `pope`, `roundshier`, `roundshierdip`

### Набор 10 — 5 юнит(ов), клипов: 1

Клипы: `death`

Юниты: `cannon_death`, `framegun_death`, `howitzer_death`, `mortar_death`, `multicannon_death`

### Набор 11 — 5 юнит(ов), клипов: 3

Клипы: `idle`, `walk`, `death`

Юниты: `bagpiper`, `drummer`, `drummer18`, `drummerrus`, `drummertur`

### Набор 12 — 5 юнит(ов), клипов: 17

Клипы: `walk`, `idle`, `idle0`, `idle1`, `death`, `attack0`, `attack1`, `prepare0`, `unprepare0`, `prepare1`, `unprepare1`, `trans01`, `trans10`, `attack0before`, `attack0after`, `attack1before`, `attack1after`

Юниты: `archer`, `archerdip`, `archersco`, `archertur`, `archerturdip`

### Набор 13 — 4 юнит(ов), клипов: 8

Клипы: `idle`, `idle0`, `idle_rest`, `walk`, `death`, `attack0`, `prepare0`, `unprepare0`

Юниты: `cossacksich`, `cossacksichdip`, `hussarpru`, `hussarswi`

### Набор 14 — 4 юнит(ов), клипов: 7

Клипы: `idle`, `walk`, `death`, `attack0`, `prepare0`, `unprepare0`, `idle0`

Юниты: `officer18`, `officerrus`, `officersco`, `officertur`

### Набор 15 — 4 юнит(ов), клипов: 18

Клипы: `walk`, `walk0`, `walkprepare0`, `walkunprepare0`, `attack1`, `attack0`, `idle`, `idle0`, `idle1`, `prepare0`, `unprepare0`, `prepare1`, `unprepare1`, `trans01`, `trans10`, `death`, `death1`, `death0`

Юниты: `musketeer18`, `musketeer18bav`, `musketeer18pru`, `musketeer18sax`

### Набор 16 — 3 юнит(ов), клипов: 7

Клипы: `idle`, `idle_rest`, `walk`, `death`, `attack0`, `prepare0`, `unprepare0`

Юниты: `hackapell`, `hussar`, `hussarhun`

### Набор 17 — 3 юнит(ов), клипов: 4

Клипы: `idle`, `walk`, `attack0`, `attack1`

Юниты: `cannon`, `cannon_wheel_left`, `cannon_wheel_right`

### Набор 18 — 3 юнит(ов), клипов: 4

Клипы: `idle`, `walk`, `next`, `attack0`

Юниты: `multicannon`, `multicannon_wheel_left`, `multicannon_wheel_right`

### Набор 19 — 2 юнит(ов), клипов: 4

Клипы: `idle`, `idle0`, `walk`, `death`

Юниты: `misflagman`, `mistrader`

### Набор 20 — 2 юнит(ов), клипов: 7

Клипы: `idle`, `walk`, `death`, `idle0`, `attack0`, `prepare0`, `unprepare0`

Юниты: `padre`, `priest`

### Набор 21 — 2 юнит(ов), клипов: 8

Клипы: `walk`, `attack0`, `prepare0`, `death`, `idle`, `unprepare0`, `idle0`, `death0`

Юниты: `musketeeraus`, `musketeerspa`

### Набор 22 — 2 юнит(ов), клипов: 7

Клипы: `walk`, `death`, `idle_rest`, `prepare0`, `unprepare0`, `idle`, `attack0`

Юниты: `croat`, `raidersco`

### Набор 23 — 1 юнит(ов), клипов: 7

Клипы: `death`, `idle`, `idle_rest`, `prepare0`, `unprepare0`, `walk`, `attack0`

Юниты: `spakh`

### Набор 24 — 1 юнит(ов), клипов: 7

Клипы: `death`, `idle_rest`, `idle`, `walk`, `attack0`, `prepare0`, `unprepare0`

Юниты: `mameluke`

### Набор 25 — 1 юнит(ов), клипов: 8

Клипы: `death`, `idle_rest`, `prepare0`, `unprepare0`, `idle`, `idle0`, `walk`, `attack0`

Юниты: `reiterpol`

### Набор 26 — 1 юнит(ов), клипов: 7

Клипы: `death`, `idle_rest`, `prepare0`, `unprepare0`, `idle`, `walk`, `attack0`

Юниты: `reiter`

### Набор 27 — 1 юнит(ов), клипов: 9

Клипы: `idle`, `idle0`, `idle_rest`, `walk`, `death`, `attack0`, `unprepare0`, `prepare0`, `death0`

Юниты: `dragoon18fra`

### Набор 28 — 1 юнит(ов), клипов: 9

Клипы: `idle`, `idle0`, `idle_rest`, `walk`, `death`, `death0`, `attack0`, `prepare0`, `unprepare0`

Юниты: `dragoon`

### Набор 29 — 1 юнит(ов), клипов: 10

Клипы: `idle`, `idle0`, `walk_`, `death`, `attack0`, `prepare0`, `unprepare0`, `walk`, `attack0v1`, `attack0full`

Юниты: `swordsmansco`

### Набор 30 — 1 юнит(ов), клипов: 22

Клипы: `idle`, `idle_rest`, `idle0`, `idle0_rest`, `idle1`, `idle1_rest`, `walk`, `death`, `death0`, `death1`, `prepare0`, `unprepare0`, `prepare1`, `unprepare1`, `trans01`, `trans10`, `attack0`, `attack1`, `attack0before`, `attack0after`, `attack1before`, `attack1after`

Юниты: `tatar`

### Набор 31 — 1 юнит(ов), клипов: 7

Клипы: `idle`, `idle_rest`, `walk`, `death`, `prepare0`, `unprepare0`, `attack0`

Юниты: `misgeneral`

### Набор 32 — 1 юнит(ов), клипов: 8

Клипы: `idle`, `walk`, `death`, `attack0`, `prepare0`, `unprepare0`, `idle0`, `attackpause0`

Юниты: `officer`

### Набор 33 — 1 юнит(ов), клипов: 11

Клипы: `walk`, `attack0`, `walk0`, `death`, `prepare0`, `walkprepare0`, `walkunprepare0`, `unprepare0`, `idle`, `idle0`, `death0`

Юниты: `pikeman18`

### Набор 34 — 1 юнит(ов), клипов: 8

Клипы: `walk`, `death`, `attack0`, `prepare0`, `unprepare0`, `idle_rest`, `idle`, `idle0`

Юниты: `wingedhussar`

### Набор 35 — 1 юнит(ов), клипов: 3

Клипы: `walk`, `death`, `idle`

Юниты: `misdonkey`

### Набор 36 — 1 юнит(ов), клипов: 8

Клипы: `walk`, `idle`, `idle0`, `death`, `death0`, `attack0`, `prepare0`, `unprepare0`

Юниты: `strelet`

### Набор 37 — 1 юнит(ов), клипов: 18

Клипы: `walk`, `walkwood`, `walkstone`, `prepare0`, `unprepare0`, `idle`, `idle0`, `death`, `construct`, `workstone`, `attack0`, `workwood`, `walkfood`, `workfood`, `idlewood`, `idlestone`, `idlefood`, `reaction`

Юниты: `peaspa`

## По юнитам (родитель -> .aaf)

| Юнит (`from`) | Файл анимаций | Клипов | Набор |
|---|---|---|---|
| `archer` | `archer.aaf` | 17 | 12 |
| `archerdip` | `archer.aaf` | 17 | 12 |
| `archersco` | `archersco.aaf` | 17 | 12 |
| `archertur` | `archertur.aaf` | 17 | 12 |
| `archerturdip` | `archertur.aaf` | 17 | 12 |
| `bagpiper` | `bagpiper.aaf` | 3 | 11 |
| `battleship` | `battleship.aaf` | 4 | 4 |
| `cannon` | `cannon.aaf` | 4 | 17 |
| `cannon_death` | `cannon_death.aaf` | 1 | 10 |
| `cannon_wheel_left` | `cannon.aaf` | 4 | 17 |
| `cannon_wheel_right` | `cannon.aaf` | 4 | 17 |
| `chaika` | `chaika.aaf` | 4 | 4 |
| `chasseur` | `chasseur.aaf` | 17 | 1 |
| `cossackdon` | `cossackdon.aaf` | 8 | 3 |
| `cossackregister` | `cossackregister.aaf` | 8 | 3 |
| `cossacksich` | `cossacksich.aaf` | 8 | 13 |
| `cossacksichdip` | `cossacksich.aaf` | 8 | 13 |
| `croat` | `croat.aaf` | 7 | 22 |
| `cuirassier` | `cuirassier.aaf` | 8 | 3 |
| `dragoon` | `dragoon.aaf` | 9 | 28 |
| `dragoon18` | `dragoon18.aaf` | 9 | 6 |
| `dragoon18dip` | `dragoon18.aaf` | 9 | 6 |
| `dragoon18fra` | `dragoon18fra.aaf` | 9 | 27 |
| `dragoon18net` | `dragoon18net.aaf` | 9 | 6 |
| `dragoon18pie` | `dragoon18pie.aaf` | 9 | 6 |
| `dragoonpol` | `dragoonpol.aaf` | 9 | 6 |
| `drummer` | `drummer.aaf` | 3 | 11 |
| `drummer18` | `drummer18.aaf` | 3 | 11 |
| `drummerrus` | `drummerrus.aaf` | 3 | 11 |
| `drummertur` | `drummertur.aaf` | 3 | 11 |
| `ferry` | `ferry.aaf` | 4 | 4 |
| `fishboat` | `fishboat.aaf` | 4 | 4 |
| `framegun` | `framegun.aaf` | 3 | 2 |
| `framegun_death` | `framegun_death.aaf` | 1 | 10 |
| `framegun_wheel_left` | `framegun.aaf` | 3 | 2 |
| `framegun_wheel_right` | `framegun.aaf` | 3 | 2 |
| `frigate` | `frigate.aaf` | 4 | 4 |
| `galley` | `galley.aaf` | 4 | 4 |
| `gauduk` | `gauduk.aaf` | 17 | 1 |
| `grenadier` | `grenadier.aaf` | 30 | 7 |
| `grenadierbav` | `grenadierbav.aaf` | 30 | 7 |
| `grenadierden` | `grenadierden.aaf` | 30 | 7 |
| `grenadierdip` | `grenadier.aaf` | 30 | 7 |
| `grenadierhun` | `grenadierhun.aaf` | 30 | 7 |
| `grenadierpru` | `grenadierpru.aaf` | 30 | 7 |
| `grenadiersax` | `grenadiersax.aaf` | 30 | 7 |
| `guardcavalrysax` | `guardcavalrysax.aaf` | 8 | 3 |
| `hackapell` | `hackapell.aaf` | 7 | 16 |
| `hetman` | `hetman.aaf` | 8 | 3 |
| `highlander` | `highlander.aaf` | 17 | 1 |
| `howitzer` | `howitzer.aaf` | 3 | 2 |
| `howitzer_death` | `howitzer_death.aaf` | 1 | 10 |
| `howitzer_wheel_left` | `howitzer.aaf` | 3 | 2 |
| `howitzer_wheel_right` | `howitzer.aaf` | 3 | 2 |
| `hussar` | `hussar.aaf` | 7 | 16 |
| `hussarhun` | `hussarhun.aaf` | 7 | 16 |
| `hussarpru` | `hussarpru.aaf` | 8 | 13 |
| `hussarswi` | `hussarswi.aaf` | 8 | 13 |
| `jagerpor` | `jagerpor.aaf` | 17 | 1 |
| `jagerswi` | `jagerswi.aaf` | 17 | 1 |
| `jannisary` | `jannisary.aaf` | 17 | 1 |
| `kingmusketeer` | `kingmusketeer.aaf` | 9 | 6 |
| `lancersco` | `lancersco.aaf` | 8 | 3 |
| `lightcavalry` | `lightcavalry.aaf` | 9 | 6 |
| `lightcavalrydip` | `lightcavalry.aaf` | 9 | 6 |
| `lightinfantry` | `lightinfantry.aaf` | 7 | 9 |
| `lightinfantrydip` | `lightinfantry.aaf` | 7 | 9 |
| `mameluke` | `mameluke.aaf` | 7 | 24 |
| `misdonkey` | `misdonkey.aaf` | 3 | 35 |
| `misflagman` | `misflagman.aaf` | 4 | 19 |
| `misgeneral` | `misgeneral.aaf` | 7 | 31 |
| `mistrader` | `mistrader.aaf` | 4 | 19 |
| `mortar` | `mortar.aaf` | 3 | 2 |
| `mortar_death` | `mortar_death.aaf` | 1 | 10 |
| `mortar_wheel_left` | `mortar.aaf` | 3 | 2 |
| `mortar_wheel_left_rear` | `mortar.aaf` | 3 | 2 |
| `mortar_wheel_right` | `mortar.aaf` | 3 | 2 |
| `mortar_wheel_right_rear` | `mortar.aaf` | 3 | 2 |
| `mullah` | `mullah.aaf` | 7 | 9 |
| `multicannon` | `multicannon.aaf` | 4 | 18 |
| `multicannon_death` | `multicannon_death.aaf` | 1 | 10 |
| `multicannon_wheel_left` | `multicannon.aaf` | 4 | 18 |
| `multicannon_wheel_right` | `multicannon.aaf` | 4 | 18 |
| `musketeer` | `musketeer.aaf` | 17 | 1 |
| `musketeer18` | `musketeer18.aaf` | 18 | 15 |
| `musketeer18bav` | `musketeer18bav.aaf` | 18 | 15 |
| `musketeer18den` | `musketeer18den.aaf` | 30 | 7 |
| `musketeer18pru` | `musketeer18pru.aaf` | 18 | 15 |
| `musketeer18sax` | `musketeer18sax.aaf` | 18 | 15 |
| `musketeeraus` | `musketeeraus.aaf` | 8 | 21 |
| `musketeernet` | `musketeernet.aaf` | 17 | 1 |
| `musketeerpol` | `musketeerpol.aaf` | 17 | 1 |
| `musketeersco` | `musketeersco.aaf` | 17 | 1 |
| `musketeerspa` | `musketeerspa.aaf` | 8 | 21 |
| `officer` | `officer.aaf` | 8 | 32 |
| `officer18` | `officer18.aaf` | 7 | 14 |
| `officerrus` | `officerrus.aaf` | 7 | 14 |
| `officersco` | `officersco.aaf` | 7 | 14 |
| `officertur` | `officertur.aaf` | 7 | 14 |
| `padre` | `padre.aaf` | 7 | 20 |
| `pandur` | `pandur.aaf` | 17 | 1 |
| `pandurhun` | `pandurhun.aaf` | 17 | 1 |
| `peaaus` | `peaaus.aaf` | 18 | 8 |
| `peaeng` | `peaeng.aaf` | 18 | 8 |
| `peapol` | `peapol.aaf` | 18 | 8 |
| `pearus` | `pearus.aaf` | 18 | 8 |
| `peasco` | `peasco.aaf` | 18 | 8 |
| `peaspa` | `peaspa.aaf` | 18 | 37 |
| `peatur` | `peatur.aaf` | 18 | 8 |
| `peaukr` | `peaukr.aaf` | 18 | 8 |
| `pikeman` | `pikeman.aaf` | 10 | 5 |
| `pikeman18` | `pikeman18.aaf` | 11 | 33 |
| `pikeman18swe` | `pikeman18swe.aaf` | 10 | 5 |
| `pikemanpol` | `pikemanpol.aaf` | 10 | 5 |
| `pikemanpor` | `pikemanpor.aaf` | 10 | 5 |
| `pikemanrus` | `pikemanrus.aaf` | 10 | 5 |
| `pikemansco` | `pikemansco.aaf` | 10 | 5 |
| `pikemanspa` | `pikemanspa.aaf` | 10 | 5 |
| `pikemanswi` | `pikemanswi.aaf` | 10 | 5 |
| `pikemantur` | `pikemantur.aaf` | 10 | 5 |
| `pope` | `pope.aaf` | 7 | 9 |
| `priest` | `priest.aaf` | 7 | 20 |
| `raidersco` | `raidersco.aaf` | 7 | 22 |
| `reiter` | `reiter.aaf` | 7 | 26 |
| `reiterpol` | `reiterpol.aaf` | 8 | 25 |
| `reiterswe` | `reiterswe.aaf` | 8 | 3 |
| `roundshier` | `roundshier.aaf` | 7 | 9 |
| `roundshierdip` | `roundshier.aaf` | 7 | 9 |
| `serdiuk` | `serdiuk.aaf` | 17 | 1 |
| `sipahi` | `sipahi.aaf` | 8 | 3 |
| `spakh` | `spakh.aaf` | 7 | 23 |
| `strelet` | `strelet.aaf` | 8 | 36 |
| `swordsmansco` | `swordsmansco.aaf` | 10 | 29 |
| `tatar` | `tatar.aaf` | 22 | 30 |
| `vityaz` | `vityaz.aaf` | 8 | 3 |
| `wingedhussar` | `wingedhussar.aaf` | 8 | 34 |
| `xebec` | `xebec.aaf` | 4 | 4 |
| `yacht` | `yacht.aaf` | 4 | 4 |
| `yachttur` | `yachttur.aaf` | 4 | 4 |
