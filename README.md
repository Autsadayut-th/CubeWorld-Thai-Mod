# Cube World Thai Universal — review materials

This source snapshot includes the Thai localization update for Cube World Retouch 1.1. The installer scripts require the Data directory from the distribution ZIP. No game executable, compiled mod, loader binary or saves are included. SHA256.txt and the original build comparison below refer to Nexus Mods file version 1.

## Retouch 1.1 localization

The update covers character selection, quests, skills and status effects, including tooltips assembled at runtime. Copy the rebuilt DLL to `Mods/ThaiMod.dll` and the two translation text files to `Mods/ThaiMod/` in an existing installation. Preserve spaces in the translation tables because some entries are sentence fragments.

If the game has lost characters in a Thai player name, put the original spelling in `Mods/ThaiMod/player_names.txt` in UTF-8, one name per line. This optional local file affects display only.

## ThaiMod.dll

Use Visual Studio 2022 with Desktop development with C++ and a Windows SDK. Open the x64 Native Tools Command Prompt, change to the repository root and run build.bat. Output is build\ThaiMod.dll. The batch file contains the complete MSVC command. This build was tested locally. The rebuilt DLL differs in size from the packaged binary (210944 vs 84480 bytes). The original build flags and exact binary provenance have not been verified. This snapshot does not establish binary equivalence.

src/ThaiMod.c implements in-process translation, including game text hooks, font handling and Retouch support.

## Third-party loader

The distributed CubeModLoader.fip is a modified CubeModLoader 7.3 binary. The original loader source is not included. The modification suppresses two startup dialogs, including the prompt to run with mods. To reproduce the distributed loader in a fresh working copy with Python 3, create scripts\LevelPoints and mod. Place the original CubeModLoader.fip in scripts\LevelPoints. Required input SHA-256 is 3B0C333BF733D158211C22918FE2DFA9605BAE8EB7FE4F7363BCB6B27E59C71C. Run python scripts\patch_silent_cml.py. This overwrites both loader copies and retains the original in backup. The output was verified against the local release archive.

## Installation behavior

Install-Thai.bat launches ThaiSetup.ps1 with process-scoped execution policy bypass. The installer copies the dictionary, font and translation module, updates mods-settings.cwb and backs up affected files under ThaiBackup. If active Retouch is found, it updates matching dictionary entries and parks a conflicting loader. Otherwise it supplies the loader only if missing.
