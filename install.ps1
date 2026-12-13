# Day of Defeat Classic Ultimate - instalador (Windows)
# Copia o pacote do mod para a sua instalação existente do Day of
# Defeat (Steam). O liblist.gam original é preservado como backup em
# liblist.gam.orig.bak e um ranks.dat existente (seus níveis salvos)
# nunca é sobrescrito.
#requires -Version 5.1
param([string]$DodDir = $env:DOD_DIR)

$ErrorActionPreference = 'Stop'
$Payload = Join-Path $PSScriptRoot 'dod'

function Find-DodDir {
    param([string]$Hint)
    if ($Hint -and (Test-Path (Join-Path $Hint 'liblist.gam'))) {
        return $Hint
    }
    $libraryRoots = New-Object System.Collections.Generic.List[string]
    # Localização do Steam pelo registro (Windows)
    foreach ($key in @('HKCU:\Software\Valve\Steam',
                       'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam',
                       'HKLM:\SOFTWARE\Valve\Steam')) {
        try {
            $v = (Get-ItemProperty -Path $key -Name InstallPath -ErrorAction Stop).InstallPath
            if ($v) { $libraryRoots.Add($v) }
        } catch { }
    }
    if (${env:ProgramFiles(x86)}) { $libraryRoots.Add("${env:ProgramFiles(x86)}\Steam") }
    if ($env:ProgramFiles) { $libraryRoots.Add("$env:ProgramFiles\Steam") }

    $candidates = foreach ($root in $libraryRoots) {
        if (-not $root -or -not (Test-Path $root)) { continue }
        $root
        $foldersVdf = Join-Path $root 'steamapps\libraryfolders.vdf'
        if (Test-Path $foldersVdf) {
            foreach ($m in [regex]::Matches((Get-Content $foldersVdf -Raw), '"path"\s+"([^"]+)"')) {
                $m.Groups[1].Value -replace '\\', '\'
            }
        }
    }
    foreach ($lib in ($candidates | Select-Object -Unique)) {
        $dod = Join-Path $lib 'steamapps\common\Half-Life\dod'
        if (Test-Path (Join-Path $dod 'liblist.gam')) { return $dod }
    }
    return $null
}

$DodDir = Find-DodDir $DodDir
if (-not $DodDir) {
    Write-Host "erro: pasta do Day of Defeat não encontrada." -ForegroundColor Red
    Write-Host "Instale o Day of Defeat pelo Steam (app 30) ou rode com:"
    Write-Host "  powershell -ExecutionPolicy Bypass -File .\install.ps1 -DodDir C:\caminho\Half-Life\dod"
    exit 1
}

Write-Host "Instalando o Day of Defeat Classic Ultimate em: $DodDir"
$liblist = Join-Path $DodDir 'liblist.gam'

# 1) Backup do liblist.gam original (uma única vez).
$backup = Join-Path $DodDir 'liblist.gam.orig.bak'
if (-not (Test-Path $backup)) {
    Copy-Item $liblist $backup
    Write-Host "backup: liblist.gam -> liblist.gam.orig.bak"
}

# 2) Copia o pacote (addons, bots e binds do usuário).
Copy-Item -Recurse -Force (Join-Path $Payload 'addons')  $DodDir\
Copy-Item -Recurse -Force (Join-Path $Payload 'new_bot') $DodDir\
Copy-Item -Force (Join-Path $Payload 'userconfig.cfg') (Join-Path $DodDir 'userconfig.cfg')

# 3) Aponta o jogo para o MetaMod (só a linha do Windows).
$content = Get-Content $liblist -Raw
$newContent = $content -replace '(?m)^gamedll\s+"[^"]*dod\.dll"', 'gamedll "addons\metamod\dlls\metamod.dll"'
if ($newContent -ne $content) {
    Set-Content -Path $liblist -Value $newContent -Encoding Ascii -NoNewline
    Write-Host "liblist.gam atualizado: gamedll -> addons\metamod\dlls\metamod.dll"
}

Write-Host ""
Write-Host "Pronto! Reinicie o Steam/jogo, crie um servidor e jogue:"
Write-Host "  Numpad 1 = menu de bots | 2/3 = rank/top | 6 = placar do modo"
Write-Host "  Numpad 7 = Team Deathmatch | 8 = Free For All | 9 = Normal"
Write-Host "Instruções completas em dod\addons\metamod\LEIA-ME_mods.txt"
