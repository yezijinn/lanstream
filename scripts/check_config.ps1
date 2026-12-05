$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.Encoding]::GetEncoding(936)
$ini = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..\config.ini'

function Get-Mtu($n) {
  $best = 0
  try {
    $ifs = @(Get-NetIPInterface -InterfaceIndex $n.InterfaceIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue)
    foreach ($if in $ifs) { if ($if.NlMtu -gt $best) { $best = [int]$if.NlMtu } }
  } catch {}
  return $best
}

function Find-Adapter($guid) {
  if ([string]::IsNullOrWhiteSpace($guid)) { return $null }
  foreach ($a in (Get-NetAdapter -ErrorAction SilentlyContinue)) {
    $cfgGuid = if ($guid -match '\{[0-9a-fA-F-]{36}\}') { $matches[0] } else { $guid }
    $g = '\Device\NPF_{' + $a.InterfaceGuid.ToString().ToUpperInvariant().Trim('{','}') + '}'
    if ($cfgGuid -ieq $g -or $cfgGuid -ieq ('{' + $a.InterfaceGuid.ToString().ToUpperInvariant().Trim('{','}') + '}')) { return $a }
  }
  return $null
}

function Find-RouteAdapter($ip) {
  try {
    $parsed = $null
    if (-not [System.Net.IPAddress]::TryParse($ip, [ref]$parsed)) { return $null }
    $r = Find-NetRoute -RemoteIPAddress $ip -ErrorAction Stop | Select-Object -First 1
    if ($null -eq $r) { return $null }
    return Get-NetAdapter -InterfaceIndex $r.InterfaceIndex -ErrorAction SilentlyContinue
  } catch {}
  return $null
}

function Read-IniLines($path) {
  $b = [IO.File]::ReadAllBytes($path)
  $enc = [Text.Encoding]::GetEncoding(936)
  $skip = 0
  if ($b.Length -ge 3 -and $b[0] -eq 0xEF -and $b[1] -eq 0xBB -and $b[2] -eq 0xBF) {
    $enc = [Text.Encoding]::UTF8
    $skip = 3
  } elseif ($b.Length -ge 2 -and $b[0] -eq 0xFF -and $b[1] -eq 0xFE) {
    $enc = [Text.Encoding]::Unicode
    $skip = 2
  } elseif ($b.Length -ge 2 -and $b[0] -eq 0xFE -and $b[1] -eq 0xFF) {
    $enc = [Text.Encoding]::BigEndianUnicode
    $skip = 2
  }
  $t = $enc.GetString($b, $skip, $b.Length - $skip)
  return ($t -split "`r?`n")
}

$payload = 0
$guid = ''
$targetIp = ''
$targetMac = ''
$protocol = 'ether'
$section = ''
if (Test-Path -LiteralPath $ini) {
  foreach ($line in (Read-IniLines $ini)) {
    if ($line -match '^\s*\[([^\]]+)\]') { $section = $matches[1].Trim() }
    if ($section -eq 'Sender') {
      if ($line -match '^\s*max_payload\s*=\s*(\d+)') { $payload = [int]$matches[1] }
      if ($line -match '^\s*adapter_guid\s*=\s*(\S*)') { $guid = $matches[1].Trim() }
      if ($line -match '^\s*target_ip\s*=\s*(\S*)') { $targetIp = $matches[1].Trim() }
      if ($line -match '^\s*target_mac\s*=\s*(\S*)') { $targetMac = $matches[1].Trim() }
      if ($line -match '^\s*protocol\s*=\s*(\S+)') { $protocol = $matches[1].Trim().ToLowerInvariant() }
    }
  }
}

if ($payload -le 0) {
  Write-Host '[配置检查] max_payload 未配置或无效。'
  Write-Host '  下一步=打开控制面板选 1 配置向导（UDP 建议 1200，ETHER 建议 1400）。'
  exit 0
}

if ($protocol -eq 'udp') {
  $parsedIp = $null
  if (-not [System.Net.IPAddress]::TryParse($targetIp, [ref]$parsedIp)) {
    Write-Host '[配置错误] UDP 模式 target_ip 不是合法 IPv4。'
    Write-Host ('  当前值=' + $(if ([string]::IsNullOrWhiteSpace($targetIp)) { '(空)' } else { $targetIp }))
    Write-Host '  下一步=打开控制面板选 1 配置向导，填写对方 IPv4，例如 192.168.1.20。'
    exit 1
  }
} elseif ($protocol -eq 'ether') {
  if ([string]::IsNullOrWhiteSpace($targetMac) -and [string]::IsNullOrWhiteSpace($targetIp)) {
    Write-Host '[配置错误] ETHER 模式 target_mac 与 target_ip 不能同时为空。'
    Write-Host '  下一步=打开控制面板选 1 配置向导，填写对方 MAC；或填写对方 IP 让程序用 ARP 解析。'
    exit 1
  }
  if (-not [string]::IsNullOrWhiteSpace($targetMac) -and
      $targetMac -notmatch '^[0-9A-Fa-f]{2}([:-][0-9A-Fa-f]{2}){5}$') {
    Write-Host '[配置错误] ETHER 模式 target_mac 格式无效。'
    Write-Host ('  当前值=' + $targetMac)
    Write-Host '  合法格式=AA:BB:CC:DD:EE:FF 或 AA-BB-CC-DD-EE-FF。下一步=回控制面板重填。'
    exit 1
  }
} else {
  Write-Host '[配置错误] protocol 只能是 ether 或 udp。'
  Write-Host ('  当前值=' + $protocol)
  Write-Host '  下一步=打开控制面板选 1 配置向导重新选择连接方式。'
  exit 1
}

$n = Find-Adapter $guid
$viaRoute = $false
if ($protocol -eq 'udp' -and $null -eq $n -and [string]::IsNullOrWhiteSpace($guid) -and $targetIp) {
  $n = Find-RouteAdapter $targetIp
  if ($null -ne $n) { $viaRoute = $true }
}

if ($null -eq $n -and -not [string]::IsNullOrWhiteSpace($guid)) {
  Write-Host '[配置错误] adapter_guid 指定的网卡不存在。'
  Write-Host ('  当前 adapter_guid=' + $guid)
  Write-Host '  下一步=打开控制面板选 1 重新选择网卡；或清空 adapter_guid 让程序按 target_ip 路由识别。'
  exit 1
}

if ($protocol -eq 'udp') {
  $ipTotal = $payload + 28
  if ($null -eq $n) {
    Write-Host '[配置检查] UDP 模式未找到配置网卡，且无法按目标 IP 识别路由网卡。'
    Write-Host ('  当前 max_payload=' + $payload + '，单包 IP 长度约 ' + $ipTotal + ' 字节。')
    Write-Host '  下一步=打开控制面板选 1 选网卡；或填写 target_ip 让程序按路由识别。'
    exit 0
  }
  if ($viaRoute) {
    Write-Host ('[配置检查] 未填写 adapter_guid，已按 target_ip=' + $targetIp + ' 的路由识别网卡。')
  }
  $mtu = Get-Mtu $n
  if ($mtu -le 0) {
    Write-Host '[配置检查] UDP 模式读取不到网卡 MTU，无法判断是否会被 IP 分片。'
    Write-Host ('  网卡=' + $n.InterfaceDescription + '，max_payload=' + $payload + '。')
    Write-Host '  下一步=打开控制面板选 2 查看网卡；无法确认时先设 max_payload=1200。'
    exit 0
  }
  if ($ipTotal -gt $mtu) {
    Write-Host '[配置错误] UDP 单包超过网卡 MTU，会触发 IP 分片；丢一片即丢整帧。'
    Write-Host ('  网卡=' + $n.InterfaceDescription + '  MTU=' + $mtu)
    Write-Host ('  当前 max_payload=' + $payload + '，单包 IP 长度约 ' + $ipTotal + ' 字节。')
    Write-Host ('  下一步=把 [Sender] max_payload 改为 ' + [Math]::Max(200, ($mtu - 28)) + ' 以下；1G/WiFi 建议 1200。')
    exit 1
  }
  if ($payload -gt 1200) {
    Write-Host '[配置提示] UDP 分片较大。'
    Write-Host ('  当前 max_payload=' + $payload + '，单包约 ' + $ipTotal + ' 字节，未超过 MTU=' + $mtu + '。')
    Write-Host '  WiFi/路由器环境建议 1200，确保两端网卡和驱动都支持；否则可能丢帧或重组失败。'
  }
  exit 0
}

$frame = $payload + 34
if ($frame -le 1500) { exit 0 }
if ($null -eq $n) {
  Write-Host '[配置检查] 指定网卡找不到，无法确认 ETHER 帧是否超过 MTU。'
  Write-Host ('  当前 max_payload=' + $payload + '，帧长约 ' + $frame + ' 字节。')
  Write-Host '  下一步=打开控制面板选 1 选择网卡。'
  exit 1
}
$mtu = Get-Mtu $n
if ($mtu -le 0) {
  Write-Host '[配置检查] 读取不到网卡 MTU，无法确认 ETHER 大帧是否可用。'
  Write-Host ('  网卡=' + $n.InterfaceDescription + '  max_payload=' + $payload + '。')
  Write-Host '  下一步=先设 max_payload=1400，或确认网卡巨型帧已开启。'
  exit 1
}
if ($mtu -lt $frame) {
  Write-Host '[配置错误] ETHER 帧超过网卡 MTU，pcap_sendpacket 会失败。'
  Write-Host ('  网卡=' + $n.InterfaceDescription + '  MTU=' + $mtu)
  Write-Host ('  当前 max_payload=' + $payload + '，帧长约 ' + $frame + ' 字节。')
  Write-Host ('  下一步=把 max_payload 改为 ' + [Math]::Max(200, ($mtu - 34)) + ' 以下，或两端开启巨型帧。')
  exit 1
}
exit 0
