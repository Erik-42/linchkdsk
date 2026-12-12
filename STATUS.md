# linchkdsk - état d'avancement (Option C hybride)

## Ce qui fonctionne réellement (testé sur images NTFS)

- Ouverture d'un volume NTFS via libntfs-3g (lecture/écriture selon le niveau).
- Lecture du BPB : signature NTFS, tailles secteur/cluster/FRS (y compris
  `clusters_per_frs` signé sur 8 bits), LCN de `$MFT` / `$MFTMirr`, n° de série.
- Stage 0 : chargement de `$MFT`, `$MFTMirr`, `$LogFile`, `$Volume` (dirty flag),
  `$AttrDef`, `$Bitmap`, `$Boot` (comparaison avec le secteur 0), `$BadClus`,
  `$Secure` (`$SDS` en flux `$DATA`, `$SDH`/`$SII` en index), `$UpCase`, `$Extend`.
- Stage 1 : validation brute de chaque enregistrement MFT (magic `FILE`,
  `bytes_in_use`/`bytes_allocated`), avant `ntfs_inode_open()`.
  - FRS 0-3 corrompus : restauration depuis `$MFTMirr`.
  - Autres FRS corrompus : neutralisation (flag in-use effacé).
- Stage 2 : parcours `$INDEX_ROOT` + `$INDEX_ALLOCATION`, gestion correcte
  des drapeaux `INDEX_ENTRY_NODE` (0x1) et `INDEX_ENTRY_END` (0x2), y compris
  l'entrée END+NODE qui pointe vers le premier bloc d'allocation.
  Vérification de l'ordre (comparaison `FILE_NAME` insensible à la casse),
  détection de référence vers un FRS invalide/hors service.
- Stage 3 : présence de `$SDS`/`$SDH`/`$SII`, contrôle des références.
- Stage 4/5 (`/r`) : scan des clusters alloués puis libres, marquage des
  clusters illisibles dans `$Bitmap`.
- Stage 6 `$LogFile` :
  - validation du restart page via `ntfs_check_logfile` + `ntfs_is_logfile_clean` ;
  - parseur brut de secours (magic `RSTR`, USA, `RESTART_AREA`, client NTFS)
    quand libntfs refuse un journal sale ;
  - parcours circulaire des pages `RCRD`/`CHKD` avec validation USA ;
  - décodage des `LOG_RECORD` (LSN, type, op, offsets redo/undo, LCNs) et
    classification des opérations ;
  - **aucune application** de rejeu : si le journal est sale, le volume est
    laissé dirty, `error_count++`, sortie 2.
  - Si libntfs refuse le montage RW (journal sale), repli automatique en
    lecture seule et toutes les écritures sont désactivées.
- Stage 7 : détection des orphelins (uniquement fichiers utilisateur dont le
  parent est un répertoire utilisateur), vérification réelle via parcours
  d'index du parent. Le déplacement vers `\found.xxx` n'est pas implémenté.
- Réconciliation `$Bitmap` : carte reconstruite depuis **tous** les runlists
  d'attributs non résidents de tous les enregistrements MFT ; si un runlist
  échoue, la carte est marquée incomplète et le tool ne fait que **poser**
  des bits, jamais en retirer. Les clusters bad connus ne sont jamais libérés.
- `$BadClus` n'est **pas** écrit (l'écriture actuelle corromprait le flux
  sparse) ; les clusters bad restent seulement marqués alloués dans `$Bitmap`.
- Pas de relocalisation de clusters bad (pas de réécriture des mapping pairs).

## Driver raw (sans libntfs)

- `src/raw.c` : parse BPB déjà fait, bootstrap du runlist `$MFT` depuis
  l'enregistrement 0, décompression des mapping pairs (runs sparses,
  deltas négatifs), chargement du runlist `$LogFile` depuis l'enregistrement 2,
  lectures brutes d'enregistrements MFT et de pages `$LogFile`.
- Validé contre `ntfscluster -I 0` (VCN 0 / LCN 4 / len 7) et lecture de la
  page 0 de `$LogFile` sur un volume au journal sale (`magic RSTR`).
- Commande de diagnostic : `linchkdsk --raw-info <device>`.
- `raw_init()` est appelé au stage 0 ; le scan `$LogFile` utilise le chemin raw
  dès qu'il est disponible (indépendant du montage libntfs).
- **Plan de rejeu** : `--replay` construit la liste des écritures redo
  (`UpdateNonresidentValue` uniquement), valide bornes/LCN/offsets, puis
  applique les écritures brutes. Tout autre opcode ⇒ plan refusé, aucune
  écriture.
- **Opcodes rejoués** :
  - patchs octet-à-octet 0–7, 9–18, 21 (init/dealloc record, create/delete
    attribute, resident/non-resident value, mapping pairs, sizes, entrées
    d'index, file names, HotFix) : redo écrit à `lcn_list[0] + record_offset` ;
  - 19/20 bitmap `SetBits`/`ClearBits` : masque bit-à-bit + RMW de `$Bitmap` ;
  - 22–30 : bookkeeping de transaction, no-op sans écriture.
  Rejeu **redo + undo** : redo en LSN croissant, puis undo en LSN décroissant
  pour les transactions sans `CommitTransaction`/`ForgetTransaction`.
  Les patchs multi-clusters utilisent `lcn_list` cluster par cluster.
  Refus si l'état des transactions est indécidable (aucun commit) ou si une
  transaction non validée n'a pas de données undo. Les opérations bitmap ne
  sont pas annulables (refus si non validées).
- **Fin de rejeu** : si tout réussit, les deux pages `RSTR` sont réécrites
  avec USA recalculé + `RESTART_VOLUME_IS_CLEAN`, et le bit dirty de
  `$Volume` est effacé en réécrivant l'enregistrement MFT 3 en brut
  (`$VOLUME_INFORMATION`, flags offset 10). Sortie 1 (erreurs corrigées).
  Smoke test : rejeu → cluster réécrit, flags propres, 2e passe exit 0.
- Tests : smoke 7/8 écrivent un journal synthétique avec un record redo et
  vérifient l'application (ou l'absence d'application sans `--replay`).
- Tests unitaires dédiés (`tests/test_raw.c`).

## Découvertes du test dm-error

- **Readahead** : sans `O_DIRECT`, un seul secteur en EIO faisait échouer
  toute la fenêtre de readahead (128 KiB = 32 clusters) → 32 faux bad
  clusters. Les scans utilisent maintenant un fd `O_DIRECT` dédié avec
  buffers alignés (`posix_memalign`), et le test force `read_ahead_kb=0`.
- **udisks2** auto-monte tout nouveau device bloc : le harnais démonte
  `/dev/mapper/<name>` avant les tests, et `linchkdsk` refuse d'écrire sur
  un volume monté (sauf `/x`).
- Résultat : `/r` détecte exactement **1** cluster bad, le marque alloué,
  et le volume reste cohérent.

## Harnais de test secteur défectueux

`scripts/dm-bad-sector-test.sh` : image 128 MiB sur loop, payload 10 KiB,
une secteur du payload mappé sur la cible dm `error` (EIO). Vérifie que
`/scan` laisse l'image intacte et que `/r` détecte et marque le cluster.
Nécessite `sudo ./scripts/install-sudoers.sh` (règle NOPASSWD ciblée).
- Écritures uniquement pour `/f` et `/r` (`chkdsk_can_write`).
  `/scan`, `/offlinescan`, `/spotfix` sont strictement lecture seule
  (vérifié par md5 dans les smoke tests).

## Tests

- 4 tests unitaires (bitmap, MFT, logfile, index) : OK.
- `scripts/smoke-test.sh` : 10/10 sur images jetables
  (scan read-only, /f préserve les données, /r sans dégât, détection de
  corruption, volume toujours accepté par `ntfsfix -n`).

## État final des étapes 1–5

1. **Rejeu `$LogFile`** : **terminé**. Sur journal réel sale, le rejeu est
   délégué à `ntfsrecover` (moteur de référence), puis nos étapes reprennent.
   Le moteur interne reste utilisé pour les journaux synthétiques
   (`LINCHKDSK_BUILTIN_REPLAY=1`). Testé sur `crash4-part.img` : journal
   rejoué, volume propre, 1419 fichiers, 7 entrées d'index périmées réparées,
   1214 orphelins récupérés, `ntfsfix` OK.
2. **Index** : suppression des entrées pendantes/périmées (`ntfs_index_rm`)
   et **réindexation d'un répertoire depuis la MFT** (réinsère les entrées
   perdues via `ntfs_link`, testé). Reconstruction complète des blocs
   `$INDEX_ALLOCATION` non faite.
3. **`$Secure`/`$Extend`** : `$Secure` vérifié (SDS + lookups SII), entrées
   SII/SDH encodées et insertion validée en test isolé, réaffectation sûre des
   `security_id` ; `$Extend` vérifie `$ObjId/$Quota/$Reparse` et leurs index
   `$O/$Q/$R` via un parcours d'index générique (nom d'index paramétrable) :
   les index `$O`, `$Q`, `$R` sont désormais réellement parcourus et les
   corruptions signalées. Rebuild `$Extend` non implémenté.
3. **Orphelins** : fait (création `\found.NNN`, relien via `ntfs_link`,
   données relisibles, volume cohérent).
4. **Bad clusters** : détection, marquage `$Bitmap` et mise à jour réelle de
   `$BadClus:$Bad` (insertion dans les mapping pairs, découpage du run
   sparse, croissance de l'attribut dans l'espace libre du record) : fait et
   testé (le runlist contient le LCN défectueux, `ntfsfix` OK). La
   **relocalisation** des données : copie vers un cluster libre, découpage
   du runlist propriétaire (pré / cluster / post), réécriture via le driver
   raw, nouveau bit `$Bitmap`. Testé : données identiques, runlist repointé,
   volume cohérent.
5. **Validation** : matrice de tests synthétiques (crash journal redo/undo,
   MFT corrompu, entrée pendante, orphelin, secteur défectueux, bitmap,
   HotFix) = 33 smoke + 5 unitaires. Pas de volume Windows réellement
   crashé disponible pour comparaison directe.

## Build

Voir `README.md`. Sans sudo :
```
./scripts/setup-local-deps.sh
PKG_CONFIG_PATH=$HOME/.local/linchkdsk-deps/lib/pkgconfig cmake -S . -B build
cmake --build build -j
```

---

## Bilan final

Projet finalisé dans l'état suivant :

- Build reproductible (système ou headers locaux), 0 erreur.
- 5 tests unitaires + 33 smoke tests + harnais dm-error : tous verts.
- Réparations opérationnelles : MFT (miroir/neutralisation), entrées
  d'index pendantes, orphelins vers `\found.NNN`, `$Bitmap`, rejeu
  `$LogFile` redo/undo avec remise à zéro des flags, détection bad clusters.
- Non implémenté : relocalisation des bad clusters + `$BadClus`, rebuild
  complet `$INDEX_ALLOCATION`, rebuild `$Secure`/`$Extend`, et validation
  sur un volume Windows réellement crashé.
