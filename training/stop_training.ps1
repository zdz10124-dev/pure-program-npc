$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$trainerProcesses = Get-CimInstance Win32_Process | Where-Object {
    $_.CommandLine -and
    ($_.CommandLine.Contains('training/trainer.py') -or $_.CommandLine.Contains('training\trainer.py')) -and
    $_.CommandLine.Contains('--target-bytes')
}
$npcProcesses = Get-CimInstance Win32_Process | Where-Object {
    $_.Name -eq 'npc_cli.exe' -and
    $_.CommandLine -and
    $_.CommandLine.Replace('\', '/').Contains($root.Replace('\', '/'))
}
$targets = @($trainerProcesses) + @($npcProcesses)
if ($targets.Count -eq 0) {
    Write-Output '没有找到正在运行的训练或 NPC 进程。'
    exit 0
}
$targets | ForEach-Object {
    Write-Output ("停止进程 {0}: {1}" -f $_.ProcessId, $_.Name)
    Stop-Process -Id $_.ProcessId -Force
}
Write-Output '训练已停止。已接受内容保留在 content/village.json，不会删除。'
