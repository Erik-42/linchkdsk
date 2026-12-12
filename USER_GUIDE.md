# linchkdsk — Mode d'emploi / User Guide

Version 1.0.0 — outil de vérification et réparation NTFS pour Linux.
Bilingual document: French first, English below.

---

# FRANÇAIS

## 1. À quoi sert linchkdsk ?

`linchkdsk` est une réimplémentation Linux des algorithmes de `chkdsk` Windows :

- vérification et réparation de la MFT (`$MFT`, `$MFTMirr`) ;
- vérification des index de répertoires (`$I30`) ;
- suppression des entrées d'index pendantes/périmées ;
- réindexation d'un répertoire depuis la MFT ;
- récupération des fichiers orphelins vers `\found.NNN` ;
- vérification et réconciliation de `$Bitmap` ;
- analyse et rejeu du journal `$LogFile` (redo/undo) ;
- détection, enregistrement et relocalisation des clusters défectueux ;
- vérification de `$Secure` (et réaffectation sûre des `security_id` manquants).

## 2. Où est le programme ?

```
/home/erik/Téléchargements/chkdsk/linchkdsk/
├── build/linchkdsk        # binaire compilé
├── src/ include/          # sources
├── tests/                 # tests unitaires
├── scripts/               # build, smoke tests, dm-error
├── README.md              # build et architecture
├── STATUS.md              # état d'avancement détaillé
└── USER_GUIDE.md          # ce document
```

Un wrapper est installé pour sudo :

```
/usr/local/bin/linchkdsk   →  build/linchkdsk
```

## 3. Compilation

Avec les paquets système :

```bash
cd /home/erik/Téléchargements/chkdsk/linchkdsk
cmake -S . -B build
cmake --build build -j$(nproc)
```

Sans droits root (headers récupérés localement) :

```bash
./scripts/setup-local-deps.sh
PKG_CONFIG_PATH=$HOME/.local/linchkdsk-deps/lib/pkgconfig cmake -S . -B build
cmake --build build -j$(nproc)
```

Dépendances : `libntfs-3g` (headers), `cmake`, `gcc`. Optionnel : `qemu-system-x86`
pour fabriquer des images de crash Windows.

## 4. Règles de sécurité (à lire avant tout)

1. **Ne jamais lancer `/f` ou `/r` sur un volume monté en écriture.**
   L'outil refuse normalement, mais démontez d'abord :

   ```bash
   sudo umount /dev/sdX1
   ```

2. **Sur un disque réel, commencez toujours par `/scan`** (lecture seule).

3. **Les réparations lourdes se font sur une copie** :

   ```bash
   sudo dd if=/dev/sdX of=/chemin/copie.img bs=4M status=progress
   # ou, si l'espace manque : ntfsclone --force -o copie.img /dev/sdX
   ```

4. `--replay` et `--secure-rebuild` sont **expérimentaux** : ils n'écrivent que
   si toutes les validations passent, sinon ils refusent et laissent le volume
   intact.

5. Un volume marqué « scheduled for check » (arrêt sale Windows) doit de
   préférence être réparé par Windows ; l'outil peut seulement l'analyser.

## 5. Commandes principales

```bash
# Analyse en lecture seule (aucune écriture)
sudo linchkdsk /dev/sdX1 /scan

# Analyse verbeuse
sudo linchkdsk /dev/sdX1 /scan /v

# Réparation standard (MFT, index, orphelins, bitmap)
sudo linchkdsk /dev/sdX1 /f

# Réparation + scan des secteurs défectueux
sudo linchkdsk /dev/sdX1 /r

# Forcer le démontage avant réparation
sudo linchkdsk /dev/sdX1 /f /x

# Rejeu du journal réel (délégué à ntfsrecover, puis réparation)
sudo linchkdsk /dev/sdX1 /f --replay

# Reconstruire les index de sécurité (expert)
sudo linchkdsk /dev/sdX1 /f --secure-rebuild

# Annuler les N derniers jeux de transactions (délégué à ntfsrecover -u N)
sudo linchkdsk /dev/sdX1 /f --undo 1
```

## 6. Options

| Option | Effet |
|--------|-------|
| `/scan` | analyse seule, lecture seule |
| `/offlinescan` | analyse hors ligne, lecture seule |
| `/spotfix` | réparation ciblée, lecture seule dans cette version |
| `/f` | réparation standard |
| `/r` | `/f` + scan/relocalisation des bad clusters |
| `/x` | force le démontage du volume |
| `/v` | sortie détaillée |
| `/c` | ignore la vérification des cycles d'index |
| `/i` | ignore la vérification des index |
| `/b` | réévalue les bad clusters (implique `/r`) |
| `/l:taille` | taille du journal (Ko) |
| `--replay` | applique un plan de rejeu `$LogFile` validé |
| `--secure-rebuild` | reconstruit `$SII`/`$SDH` depuis `$SDS` et réaffecte les `security_id` manquants |

## 7. Codes de sortie

| Code | Signification |
|------|---------------|
| 0 | Aucune erreur détectée |
| 1 | Erreurs trouvées et corrigées |
| 2 | Erreurs trouvées, non corrigées (lecture seule/refus) |
| 4 | Erreur interne / volume impossible à ouvrir |

## 8. Commandes de diagnostic

```bash
# BPB + runlists $MFT/$LogFile/$Bitmap/$BadClus, sans montage
sudo linchkdsk --raw-info /dev/sdX1

# Test : transforme un fichier en orphelin (ne pas utiliser en production)
linchkdsk --orphan-test image.img /chemin/fichier

# Test : réindexe un répertoire depuis la MFT
linchkdsk --reindex image.img 5

# Test : relocalise un cluster vers un cluster libre
linchkdsk --relocate image.img 12345
```

## 9. Tester sans risque

```bash
# Image jetable de 64 Mo
truncate -s 64M /tmp/test.img
mkfs.ntfs -F -Q /tmp/test.img
./build/linchkdsk /tmp/test.img /scan /v
./build/linchkdsk /tmp/test.img /f

# Suite de tests complète (images jetables)
./scripts/smoke-test.sh

# Test secteur défectueux simulé (loop + device-mapper, nécessite sudo ciblé)
sudo ./scripts/install-sudoers.sh   # une fois
./scripts/dm-bad-sector-test.sh
```

## 10. Limites connues

- Rejeu `$LogFile` d'un journal Windows réel : analyse fiable, **écriture
  volontairement refusée** tant que la sémantique commit/undo réelle n'est pas
  validée.
- Rebuild complet d'un `$INDEX_ALLOCATION` corrompu : non implémenté
  (suppression/réinsertion ciblée uniquement).
- Rebuild `$Extend` (`$ObjId`, `$Quota`, `$Reparse`) : non implémenté.
- UNDO complet (create/delete d'attributs, entrées d'index) : partiel.
- Validation croisée avec Windows `chkdsk` sur volume réellement crashé :
  non finalisée.

## 11. En cas de problème

- « Volume is mounted » : démontez ou utilisez `/x`.
- « $LogFile is dirty » : journal non rejoué ; utilisez Windows ou `--replay`
  sur une copie.
- « Volume is read-only for this run » : montage RW impossible (journal sale) ;
  aucune écriture ne sera tentée.
- Sauvegardez toujours les données importantes avant toute réparation.

---

# ENGLISH

## 1. What is linchkdsk?

A Linux reimplementation of the Windows `chkdsk` algorithms:

- Master File Table verification and repair (`$MFT`, `$MFTMirr`);
- directory index (`$I30`) verification;
- removal of dangling/stale index entries;
- directory re-indexing from MFT data;
- orphan recovery into `\found.NNN`;
- `$Bitmap` verification and reconciliation;
- `$LogFile` analysis and replay (redo/undo);
- bad-cluster detection, recording and relocation;
- `$Secure` verification (and safe `security_id` reassignment).

## 2. Where is it?

```
/home/erik/Téléchargements/chkdsk/linchkdsk/
├── build/linchkdsk        # compiled binary
├── src/ include/          # sources
├── tests/                 # unit tests
├── scripts/               # build, smoke tests, dm-error
├── README.md              # build and architecture
├── STATUS.md              # detailed status
└── USER_GUIDE.md          # this document
```

Sudo wrapper:

```
/usr/local/bin/linchkdsk   →  build/linchkdsk
```

## 3. Building

System packages:

```bash
cd /home/erik/Téléchargements/chkdsk/linchkdsk
cmake -S . -B build
cmake --build build -j$(nproc)
```

Root-free (local headers):

```bash
./scripts/setup-local-deps.sh
PKG_CONFIG_PATH=$HOME/.local/linchkdsk-deps/lib/pkgconfig cmake -S . -B build
cmake --build build -j$(nproc)
```

## 4. Safety rules (read first)

1. **Never run `/f` or `/r` on a writable mounted volume.** The tool normally
   refuses; unmount first:

   ```bash
   sudo umount /dev/sdX1
   ```

2. **On a real disk, always start with `/scan`** (read-only).

3. **Do heavy repairs on a copy**:

   ```bash
   sudo dd if=/dev/sdX of=/path/copy.img bs=4M status=progress
   # or, when space is short: ntfsclone --force -o copy.img /dev/sdX
   ```

4. `--replay` and `--secure-rebuild` are **experimental**: they only write when
   all validations pass; otherwise they refuse and leave the volume untouched.

5. A volume flagged “scheduled for check” (unclean Windows shutdown) should
   preferably be repaired by Windows; the tool can only analyse it.

## 5. Main commands

```bash
# Read-only analysis (no writes)
sudo linchkdsk /dev/sdX1 /scan

# Verbose analysis
sudo linchkdsk /dev/sdX1 /scan /v

# Standard repair (MFT, indexes, orphans, bitmap)
sudo linchkdsk /dev/sdX1 /f

# Repair + bad-sector scan
sudo linchkdsk /dev/sdX1 /r

# Force dismount before repair
sudo linchkdsk /dev/sdX1 /f /x

# Real journal replay (delegated to ntfsrecover, then repair)
sudo linchkdsk /dev/sdX1 /f --replay

# Rebuild security indexes (expert)
sudo linchkdsk /dev/sdX1 /f --secure-rebuild

# Undo the last N transaction sets (delegated to ntfsrecover -u N)
sudo linchkdsk /dev/sdX1 /f --undo 1
```

## 6. Options

| Option | Effect |
|--------|--------|
| `/scan` | read-only check |
| `/offlinescan` | read-only offline check |
| `/spotfix` | targeted repair; read-only in this version |
| `/f` | standard repair |
| `/r` | `/f` plus bad-cluster scan/relocation |
| `/x` | force volume dismount |
| `/v` | verbose output |
| `/c` | skip index cycle checks |
| `/i` | skip index verification |
| `/b` | re-evaluate bad clusters (implies `/r`) |
| `/l:size` | log file size (KB) |
| `--replay` | apply a validated `$LogFile` redo/undo plan |
| `--secure-rebuild` | rebuild `$SII`/`$SDH` from `$SDS`, reassign missing `security_id`s |

## 7. Exit codes

| Code | Meaning |
|------|---------|
| 0 | No errors found |
| 1 | Errors found and fixed |
| 2 | Errors found, not fixed (read-only/refused) |
| 4 | Internal error / volume could not be opened |

## 8. Diagnostic commands

```bash
# BPB + $MFT/$LogFile/$Bitmap/$BadClus runlists, no mount
sudo linchkdsk --raw-info /dev/sdX1

# Test only: turn a file into an orphan
linchkdsk --orphan-test image.img /path/file

# Test only: re-index a directory from the MFT
linchkdsk --reindex image.img 5

# Test only: relocate one cluster to a free cluster
linchkdsk --relocate image.img 12345
```

## 9. Safe testing

```bash
truncate -s 64M /tmp/test.img
mkfs.ntfs -F -Q /tmp/test.img
./build/linchkdsk /tmp/test.img /scan /v
./build/linchkdsk /tmp/test.img /f

./scripts/smoke-test.sh              # full test suite on throwaway images
sudo ./scripts/install-sudoers.sh    # once, for dm-error harness
./scripts/dm-bad-sector-test.sh
```

## 10. Known limitations

- Real Windows `$LogFile` replay: analysis is reliable, **writes are
  deliberately refused** until commit/undo semantics are validated.
- Full rebuild of a corrupt `$INDEX_ALLOCATION`: not implemented (targeted
  removal/reinsertion only).
- `$Extend` rebuild (`$ObjId`, `$Quota`, `$Reparse`): not implemented.
- Full UNDO (attribute create/delete, index entries): partial.
- Cross-validation against Windows `chkdsk` on a real crashed volume: not
  finalised.

## 11. Troubleshooting

- “Volume is mounted”: unmount or use `/x`.
- “$LogFile is dirty”: journal not replayed; use Windows or `--replay` on a
  copy.
- “Volume is read-only for this run”: RW mount impossible (dirty journal); no
  writes will be attempted.
- Always back up important data before any repair.
