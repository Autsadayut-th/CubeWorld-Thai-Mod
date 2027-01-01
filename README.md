# Cube World ภาษาไทย

**Windows 64 บิต · Steam · รองรับ Cube World Retouch 1.1**

อ่านเมนู เลือกอาชีพ วางแผนลงแต้มสกิล และติดตามเควสเป็นภาษาไทยได้ในเกม ม็อดใช้ช่องภาษา English และคงชื่อผู้เล่นตามที่ตั้งไว้

**[ดาวน์โหลดตัวติดตั้ง v1.1.0 สำหรับ Windows](https://github.com/Autsadayut-th/CubeWorld-Thai-Mod/releases/download/v1.1.0/CubeWorld-Thai-v1.1.0.zip)** · [ดูรุ่นทั้งหมด](https://github.com/Autsadayut-th/CubeWorld-Thai-Mod/releases) · [แจ้งปัญหาคำแปล](https://github.com/Autsadayut-th/CubeWorld-Thai-Mod/issues)

![เมนูหลัก Cube World ภาษาไทย](docs/screenshots/menu.png)

## ติดตั้งหรืออัปเดต

1. ปิดเกม ดาวน์โหลด **CubeWorld-Thai-v1.1.0.zip** จากลิงก์ด้านบน แล้วเลือก **Extract All / แตกไฟล์ทั้งหมด** ไฟล์ Source code ของ GitHub ไม่มีโฟลเดอร์ Data
2. เปิดโฟลเดอร์ที่แตกไฟล์ ดับเบิลคลิก **Install-Thai.bat** แล้วเลือกโฟลเดอร์ **Cube World** ที่มีไฟล์ **cubeworld.exe**
3. รอจนขึ้นข้อความ **ติดตั้งภาษาไทยสำเร็จ** เปิดเกมผ่าน Steam แล้วเลือกภาษา **English** หากเมนูยังเป็นอังกฤษ

หาโฟลเดอร์เกมได้จาก Steam โดยคลิกขวาที่ Cube World → Manage → Browse local files

ตัวติดตั้งตรวจหา Retouch อัตโนมัติ หากใช้ Retouch ให้ติดตั้ง Retouch ก่อนลงภาษาไทย หากไม่มีตัวโหลดม็อด ตัวติดตั้งจะเพิ่ม CubeModLoader ให้ ไฟล์ติดตั้งนี้ไม่มีตัวเกมหรือ Retouch

## ตัวอย่างในเกม

| เควสในพื้นที่และภารกิจรายวัน | ผังสกิลและรายละเอียดแต่ละเลเวล |
| --- | --- |
| [![เควส](docs/screenshots/quests.png)](docs/screenshots/quests.png) | [![สกิล](docs/screenshots/skills.png)](docs/screenshots/skills.png) |
| **ปุ่มควบคุมและการต่อสู้** | **เลเวล ชื่อผู้เล่น และแถบติดตามเควส** |
| [![ปุ่มควบคุม](docs/screenshots/controls.png)](docs/screenshots/controls.png) | [![หน้าจอขณะเล่น](docs/screenshots/hud.png)](docs/screenshots/hud.png) |

[เปิดภาพปุ่มลัดอีกภาพแบบเต็มขนาด](docs/screenshots/hotkeys.png)

## มีอะไรใหม่ใน v1.1.0

- ปรับคำแปลหน้าตัวละคร 10 เผ่าและ 4 อาชีพ พร้อมปรับระยะห่างระหว่างชื่อกับเลเวล
- เพิ่มคำอธิบายสกิล บัฟ ดีบัฟ และเควสที่เปลี่ยนตามจำนวนครั้ง เปอร์เซ็นต์ หรือปุ่มที่ตั้งไว้
- เพิ่มการแสดงชื่อไทยที่เกมบันทึกผิด ดูวิธีตั้งค่าด้านล่าง

บางข้อความที่ประกอบระหว่างเล่นอาจยังเป็นอังกฤษ หากพบคำแปลตกหล่น โปรดแนบภาพ พร้อมระบุเผ่า อาชีพ และรุ่นของ Retouch ที่ใช้

## คำถามที่พบบ่อย

**ชื่อไทยแสดงเพี้ยนทำอย่างไร**  
สร้างไฟล์ `Mods/ThaiMod/player_names.txt` ในโฟลเดอร์เกม บันทึกแบบ UTF-8 ใส่ชื่อที่สะกดถูกต้องบรรทัดละหนึ่งชื่อ แล้วเปิดเกมใหม่ ไฟล์นี้ใช้แก้การแสดงผลเท่านั้น

**ย้อนกลับได้ไหม**  
ปิดเกม เปิด `ThaiBackup` ในโฟลเดอร์เกม แล้วเลือกโฟลเดอร์ตามเวลาที่ต้องการย้อนกลับ คัดลอกไฟล์ที่สำรองไว้กลับไปตามตำแหน่งเดิม ดูรายชื่อไฟล์ที่เพิ่มตอนติดตั้งใน `new-files.txt` และนำออกเฉพาะไฟล์ที่ยังไม่ได้แก้ไขเอง หากใช้ Retouch ร่วมกับ CubeModLoader ตัวติดตั้งจะเก็บตัวโหลดที่ซ้ำไว้ในโฟลเดอร์สำรองด้วย

---

<details>
<summary>Build notes and original review information</summary>

ThaiMod.dll` and the two translation text files to `Mods/ThaiMod/` in an existing installation. Preserve spaces in the translation tables because some entries are sentence fragments.

If the game has lost characters in a Thai player name, put the original spelling in `Mods/ThaiMod/player_names.txt` in UTF-8, one name per line. This optional local file affects display only.

## ThaiMod.dll

Use Visual Studio 2022 with Desktop development with C++ and a Windows SDK. Open the x64 Native Tools Command Prompt, change to the repository root and run build.bat. Output is build\ThaiMod.dll. The batch file contains the complete MSVC command. The following comparison and SHA256.txt refer to the original v1.0.0 review build. The rebuilt DLL differs in size from the packaged binary (210944 vs 84480 bytes). The original build flags and exact binary provenance have not been verified. This snapshot does not establish binary equivalence.

src/ThaiMod.c implements in-process translation, including game text hooks, font handling and Retouch support.

## Third-party loader

The v1.0.0 CubeModLoader.fip was a modified CubeModLoader 7.3 binary. The original loader source is not included. The modification suppresses two startup dialogs, including the prompt to run with mods. To reproduce the distributed loader in a fresh working copy with Python 3, create scripts\LevelPoints and mod. Place the original CubeModLoader.fip in scripts\LevelPoints. Required input SHA-256 is 3B0C333BF733D158211C22918FE2DFA9605BAE8EB7FE4F7363BCB6B27E59C71C. Run python scripts\patch_silent_cml.py. This overwrites both loader copies and retains the original in backup. The output was verified against the local release archive.

## Installation behavior

Install-Thai.bat launches ThaiSetup.ps1 with process-scoped execution policy bypass. The installer copies the dictionary, font and translation module, updates mods-settings.cwb and backs up affected files under ThaiBackup. If active Retouch is found, it updates matching dictionary entries and parks a conflicting loader. Otherwise it supplies the loader only if missing.

The v1.1.0 installer includes the original CubeModLoader 7.3 binary with its startup dialogs. The ThaiMod.dll in this release was built with clang -O2 -shared -s src/ThaiMod.c -o ThaiMod.dll -luser32 -lgdi32.

</details>
