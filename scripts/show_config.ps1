[Console]::OutputEncoding = [Text.Encoding]::GetEncoding(936)
$ErrorActionPreference = 'SilentlyContinue'
$ini = Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) '..\config.ini'

function Get-LinkGbps($n) {
  $s = [string]$n.LinkSpeed
  $m = [regex]::Match($s, '(\d+(?:\.\d+)?)\s*Gbps')
  if ($m.Success) { return [double]::Parse($m.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture) }
  $m = [regex]::Match($s, '(\d+(?:\.\d+)?)\s*Mbps')
  if ($m.Success) { return ([double]::Parse($m.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture) / 1000.0) }
  return 0.0
}

function Get-Mtu($n) {
  $best = 0
  $ifs = @(Get-NetIPInterface -InterfaceIndex $n.InterfaceIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue)
  foreach ($if in $ifs) { if ($if.NlMtu -gt $best) { $best = [int]$if.NlMtu } }
  return $best
}

$cfg = @{}
$section = ''
if (Test-Path -LiteralPath $ini) {
  foreach ($line in (Get-Content -LiteralPath $ini -Encoding Default)) {
    if ($line -match '^\s*\[([^\]]+)\]') { $section = $matches[1].Trim() }
    if ($line -match '^\s*([A-Za-z0-9_]+)\s*=\s*(.*)$') {
      $cfg[$section + '.' + $matches[1].Trim()] = $matches[2].Trim()
    }
  }
}

$role = $cfg['app.role']
if (-not $role) { $roleText = '未设置（默认按钮不显示）' }
elseif ($role -eq 'sender') { $roleText = '发送端（sender）' }
else { $roleText = '接收端（receiver）' }

$section = if ($role -eq 'receiver') { 'Receiver' } else { 'Sender' }
$guid = $cfg[$section + '.adapter_guid']
$targetIp = $cfg['Sender.target_ip']
$targetMac = $cfg['Sender.target_mac']
$crop = $cfg[$section + '.crop']
$fps = $cfg['Sender.fps']
$quality = $cfg['Sender.quality']
$payload = $cfg['Sender.max_payload']
$udpRaw = $cfg['Sender.udp_raw']
$protocol = $cfg[$section + '.protocol']
if (-not $protocol) { $protocol = 'ether' }
$port = if ($section -eq 'Receiver') { $cfg['Receiver.listen_port'] } else { $cfg['Sender.port'] }
if (-not $port) { $port = '4456' }
$isUdp = ($protocol -eq 'udp')
if ($isUdp -and $section -eq 'Sender') {
  Write-Host ('  UDP 封装：' + $(if ($udpRaw -eq '1') { '裸 JPEG（>60000B 回退分片）' } else { 'LSTR 分片' }))
}

$nic = $null
if ($guid) {
  foreach ($a in (Get-NetAdapter -ErrorAction SilentlyContinue)) {
    $g = '\Device\NPF_{' + $a.InterfaceGuid.ToString().ToUpperInvariant().Trim('{','}') + '}'
    if ($g -eq $guid) { $nic = $a; break }
  }
}
$nicText = if ($nic) { $nic.InterfaceDescription + '  GUID=' + $guid } else { '找不到该网卡（GUID=' + $(if ($guid) { $guid } else { '空' }) + '）' }

Write-Host '==================== 启动前摘要 ===================='
Write-Host ('  机器角色：' + $roleText)
Write-Host ('  连接方式/协议：' + $(if ($isUdp) { 'WiFi / 路由器（UDP）' } else { '网线直连（ETHER）' }) + '  protocol=' + $protocol)
Write-Host ('  端口：' + $port + '  发送/接收两端必须一致')
if (-not $isUdp) {
  Write-Host ('  网卡：' + $nicText)
  if ($role -ne 'receiver') {
    Write-Host ('  对端 IP：' + $(if ($targetIp) { $targetIp } else { '空' }) + '   对端 MAC：' + $(if ($targetMac) { $targetMac } else { '空' }))
  }
} else {
  Write-Host '  UDP 模式：不需要网卡 GUID 和 MAC，也不需要 Npcap/管理员。'
  Write-Host '  对端 IP：' + $(if ($targetIp) { $targetIp } else { '空（接收端不用填）' })
}
Write-Host ('  裁剪：' + $(if ($crop) { $crop } else { '空' }) + '  帧率：' + $(if ($fps) { $fps } else { '空' }) + '  画质：' + $(if ($quality) { $quality } else { '空' }) + '  分片：' + $(if ($payload) { $payload } else { '空' }) + ' 字节/片')

$p = 0
if ($payload -match '^\d+$') { $p = [int]$payload }
if ($isUdp) {
  # UDP：帧长 = 20B FrameHeader + 分片；超过 IPv4 MTU 会被 IP 分片，WiFi 下丢包风险高。
  $udpFrame = $p + 20
  if ($p -gt 0 -and $udpFrame -gt 1200) {
    Write-Host ('  UDP 单片约 ' + $udpFrame + ' 字节（20B 帧头 + 分片），超过 1200 时 WiFi 易丢包。')
    Write-Host '  [建议] 回控制面板选 1 配置向导，选【2 WiFi/路由器 UDP】重生成 1200 分片。'
  } elseif ($p -gt 0) {
    Write-Host ('  UDP 分片风险：低（单片约 ' + $udpFrame + ' 字节，适合 WiFi/路由器）。')
  } else {
    Write-Host '  UDP 分片：未设置（建议 1200）。'
  }
  Write-Host ('  防火墙：需在两端系统防火墙放行 UDP 端口 ' + $port + '，否则收不到画面。')
} elseif ($role -ne 'receiver') {
  # ETHER：帧长 = 14B 以太网头 + 20B FrameHeader + 分片；巨型帧需 2.5G 且 MTU>=8034。
  $frame = $p + 34
  if ($nic) {
    $gbps = Get-LinkGbps $nic
    $mtu = Get-Mtu $nic
    $fast = $gbps -ge 2.5
    if ($p -gt 0 -and $frame -gt 1500 -and -not ($fast -and $mtu -ge $frame)) {
      Write-Host ('  MTU：' + $(if ($mtu -gt 0) { $mtu } else { '读不到' }) + '  速率：' + $gbps + 'Gbps  帧长约 ' + $frame + ' 字节')
      Write-Host '  [警告] 帧长超过网卡 MTU，分片会被拆包甚至丢弃。回控制面板选 1 配置向导重配 1400。'
    } elseif ($p -gt 0) {
      Write-Host ('  MTU：' + $(if ($mtu -gt 0) { $mtu } else { '读不到' }) + '  速率：' + $gbps + 'Gbps  分片风险：低')
    }
  } else {
    Write-Host '  MTU：无法读取（未找到网卡），分片风险未知，回控制面板选 1 重配。'
  }
}
Write-Host '  按 Ctrl+C 停止。启动前请确认对端已开启且协议/端口一致。'
Write-Host '===================================================='
$answer = Read-Host '输入 0 返回上一步；其他键或直接回车开始'
if ($answer.Trim() -eq '0') { exit 1 }
exit 0
