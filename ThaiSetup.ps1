param([string]$GameDir)
$ErrorActionPreference='Stop'
function Set-ModsSettingsCwb([string]$gameDir, [hashtable]$modStates, [string[]]$removeMods) {
    $cwb = Join-Path $gameDir 'mods-settings.cwb'
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    $existing = New-Object System.Collections.Generic.List[string]
    $handled = @{}

    if (Test-Path -LiteralPath $cwb) {

        foreach ($raw in [System.IO.File]::ReadAllLines($cwb)) {
            $ln = $raw.Trim()
            if ($ln.Length -eq 0) { continue }
            $normKey = $null
            if ($ln -match '^(Mods[\\/][^:]+):') {
                $normKey = ($Matches[1] -replace '/', '\')
            }
            if ($normKey -and $removeMods -and ($removeMods -contains $normKey)) {
                continue
            }
            if ($normKey -and $modStates.ContainsKey($normKey)) {
                $val = if ($modStates[$normKey]) { '1' } else { '0' }
                $existing.Add("${normKey}:${val}")
                $handled[$normKey] = $true
            } else {
                $existing.Add($ln)
            }
        }
    }

    foreach ($k in $modStates.Keys) {
        if (-not $handled.ContainsKey($k)) {
            $val = if ($modStates[$k]) { '1' } else { '0' }
            $existing.Add("${k}:${val}")
        }
    }

    $content = if ($existing.Count -gt 0) { ($existing -join "`r`n") + "`r`n" } else { '' }
    [System.IO.File]::WriteAllText($cwb, $content, $utf8NoBom)
}

function Update-RetouchDictionary([string]$gameDir, [string]$backupDir, [string]$modDir, [scriptblock]$logFn) {
    $file = Join-Path $gameDir 'Mods\CubeWorldRetouch\dict_en.xml'
    if (-not (Test-Path -LiteralPath $file)) { return }
    $templatePath = Join-Path $modDir 'dict_en.xml'
    if (-not (Test-Path -LiteralPath $templatePath)) { return }

    $original = [System.IO.File]::ReadAllText($file)
    $result = $original
    $template = [System.IO.File]::ReadAllText($templatePath)
    $names = @{
        BrownAlpaca         = 'อัลปากาสีน้ำตาล'
        BlueTurtle          = 'เต่าสีน้ำเงิน'
        BrownCat            = 'แมวสีน้ำตาล'
        WhiteCat            = 'แมวสีขาว'
        GreenSlime          = 'สไลม์สีเขียว'
        PinkSlime           = 'สไลม์สีชมพู'
        YellowSlime         = 'สไลม์สีเหลือง'
        BlueSlime           = 'สไลม์สีน้ำเงิน'
        SkillWaterExplosion = 'ระเบิดวารี'
        SkillFlameTorrent   = 'กระแสเพลิง'
    }
    foreach ($id in $names.Keys) {
        $v = $names[$id]
        if (-not $id.StartsWith('Skill')) { $v = '{ #plural ' + $v + ' | ' + $v + ' }' }
        $pattern = '(<(?:name|speech) id="' + $id + '"[^>]*>\s*)[^<]+?(\s*</)'
        $result = $result -creplace $pattern, ('${1}' + $v + '${2}')
    }
    foreach ($id in 'QuicksandTrap', 'ShadowShooter', 'FlameRush', 'WaterBubbles') {
        foreach ($kind in 'description', 'details') {
            $pattern = '<speech id="' + $kind + ':Skill' + $id + '">[^<]*</speech>'
            $replacement = [regex]::Match($template, $pattern).Value
            if ($replacement) { $result = $result -creplace $pattern, $replacement.Replace('$', '$$') }
        }
    }
    if ($result -ceq $original) { return }
    [xml]$null = $result
    $save = Join-Path $backupDir 'retouch-dict_en.xml'
    if (-not (Test-Path -LiteralPath $save)) { Copy-Item -LiteralPath $file -Destination $save }
    [System.IO.File]::WriteAllText($file, $result, [System.Text.UTF8Encoding]::new($false))
    if ($logFn) { & $logFn 'อัปเดตชื่อและคำอธิบายสกิลใน Retouch แล้ว' }
}

if(!$GameDir){
    Add-Type -AssemblyName System.Windows.Forms
    $dialog=New-Object Windows.Forms.FolderBrowserDialog
    $dialog.Description='เลือกโฟลเดอร์ Cube World ที่มี cubeworld.exe'
    $dialog.ShowNewFolderButton=$false
    $dialog.SelectedPath="${env:ProgramFiles(x86)}\Steam\steamapps\common\Cube World"
    if($dialog.ShowDialog() -ne 'OK'){return}
    $GameDir=$dialog.SelectedPath
}
$g=(Get-Item -LiteralPath $GameDir).FullName
if(!(Test-Path -LiteralPath "$g\cubeworld.exe" -PathType Leaf)){throw 'ไม่พบ cubeworld.exe'}
if(Get-Process cubeworld -ErrorAction SilentlyContinue){throw 'กรุณาปิดเกมก่อนติดตั้ง'}
$data="$PSScriptRoot\Data"
$ret=Test-Path -LiteralPath "$g\CubeWorldRetouch.fip" -PathType Leaf
$cml=Test-Path -LiteralPath "$g\CubeModLoader.fip" -PathType Leaf
$mode=if($ret){'Retouch'}else{'CubeModLoader'}
Write-Host "โหมด $mode"
$files=@('dict_en.xml','resource1.dat','resource2.dat','Mods\ThaiMod.dll','Mods\ThaiMod\font.ttf','Mods\ThaiMod\ui_th.txt','Mods\ThaiMod\retouch_th.txt')
if(!$ret -and !$cml){$files+='CubeModLoader.fip'}
foreach($f in $files){if(!(Test-Path -LiteralPath "$data\$f" -PathType Leaf)){throw "Missing $f"}}
$bak="$g\ThaiBackup\$(Get-Date -Format yyyyMMdd-HHmmss-fff)"
$targets=$files+@('mods-settings.cwb')
if($ret){$targets+='Mods\CubeWorldRetouch\dict_en.xml'}
if($ret -and $cml){$targets+='CubeModLoader.fip'}
[IO.Directory]::CreateDirectory($bak) | Out-Null
foreach($f in $targets){
    if(Test-Path -LiteralPath "$g\$f" -PathType Leaf){
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName("$bak\$f")) | Out-Null
        [IO.File]::Copy("$g\$f","$bak\$f")
    }else{Add-Content -LiteralPath "$bak\new-files.txt" -Value $f -Encoding ascii}
}
Write-Host "สำรองไว้ที่ $bak"
try{
    [IO.Directory]::CreateDirectory("$g\Mods\ThaiMod") | Out-Null
    if($ret){
        Update-RetouchDictionary $g $bak $data {param($msg) Write-Host $msg}
        if($cml){Move-Item -LiteralPath "$g\CubeModLoader.fip" -Destination "$bak\CubeModLoader.fip.disabled"}
    }
    foreach($f in $files){[IO.File]::Copy("$data\$f","$g\$f",$true)}
    Set-ModsSettingsCwb $g @{'Mods\ThaiMod.dll'=$true} @()
    Write-Host "ติดตั้งภาษาไทยสำเร็จ ($mode) เลือก English ในเกม" -ForegroundColor Green
}catch{
    $failure=$_
    foreach($f in $targets){
        if(Test-Path -LiteralPath "$bak\$f"){Copy-Item -LiteralPath "$bak\$f" -Destination "$g\$f" -Force -ErrorAction Continue}
        elseif(Test-Path -LiteralPath "$g\$f" -PathType Leaf){Remove-Item -LiteralPath "$g\$f" -ErrorAction Continue}
    }
    throw $failure
}
