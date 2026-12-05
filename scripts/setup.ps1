$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.Encoding]::GetEncoding(936)
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$ini  = Join-Path (Split-Path -Parent $root) 'config.ini'

function Good-Mac($s) {
  if ($s -match '^([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$') {
    return (($s -replace '-', ':').ToUpperInvariant())
  }
  return $null
}

function Good-Ip($s) {
  if ($s -notmatch '^(\d{1,3}\.){3}\d{1,3}$') { return $false }
  foreach ($part in ($s -split '\.')) {
    if ([int]$part -gt 255) { return $false }
  }
  return $true
}

function Find-PeerMac($ip) {
  if (-not $ip) { return $null }
  if (-not (Good-Ip $ip)) { return $null }
  $null = & ping.exe -n 1 -w 1000 $ip 2>$null
  $lines = & arp.exe -a $ip 2>$null
  foreach ($line in $lines) {
    if ($line -match '(([0-9A-Fa-f]{2}[-:]){5}[0-9A-Fa-f]{2})') {
      return (($matches[1] -replace '-', ':').ToUpperInvariant())
    }
  }
  return $null
}

function Read-Line($prompt) {
  $v = Read-Host $prompt
  if ($null -eq $v) { return '' }
  return ([string]$v).Trim()
}

function Get-LinkGbps($n) {
  $s = [string]$n.LinkSpeed
  $m = [regex]::Match($s, '(\d+(?:\.\d+)?)\s*Gbps')
  if ($m.Success) {
    return [double]::Parse($m.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture)
  }
  $m = [regex]::Match($s, '(\d+(?:\.\d+)?)\s*Mbps')
  if ($m.Success) {
    return ([double]::Parse($m.Groups[1].Value, [Globalization.CultureInfo]::InvariantCulture) / 1000.0)
  }
  return 0.0
}

function Is-Fast($n) { return ((Get-LinkGbps $n) -ge 2.5) }

function Get-Mtu($n) {
  # 只看 NlMtu：实际生效的 IPv4 MTU。
  # 网卡驱动里设置的巨型帧=9014，若未生效，这里读到的还是 1500。
  # 取 max 才不会被虚拟网卡的 1500 拖累。
  $best = 0
  try {
    $ifs = @(Get-NetIPInterface -InterfaceIndex $n.InterfaceIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue)
    foreach ($if in $ifs) { if ($if.NlMtu -gt $best) { $best = [int]$if.NlMtu } }
  } catch {}
  return $best
}

function Ask-Role {
  for ($i = 0; $i -lt 3; $i++) {
    Write-Host ''
    Write-Host '这台电脑要做什么？'
    Write-Host '  1 = 发送端（采集摄像头/屏幕画面并发出去）'
    Write-Host '  2 = 接收端（收画面，给视觉识别用）'
    $a = Read-Line '请输入 1 或 2'
    if ($a -eq '1' -or $a -eq '2') { return $a }
    Write-Host '[输入无效] 只能输入 1 或 2，请重新输入。'
  }
  Write-Host '[输入无效] 连续 3 次错误，程序退出。'
  exit 1
}

function Ask-Connection {
  for ($i = 0; $i -lt 3; $i++) {
    Write-Host ''
    Write-Host '两台电脑怎么连的？'
    Write-Host '  1 = 网线直连（走 ETHER，需要 Npcap + 管理员，可开巨型帧）'
    Write-Host '  2 = WiFi 或路由器（走 UDP，不需要 Npcap/管理员，防火墙放行 4456）'
    $a = Read-Line '请输入 1 或 2'
    if ($a -eq '1' -or $a -eq '2') { return $a }
    Write-Host '[输入无效] 只能输入 1 或 2，请重新输入。'
  }
  Write-Host '[输入无效] 连续 3 次错误，程序退出。'
  exit 1
}

function Ask-Nic {
  $nics = @(Get-NetAdapter | Where-Object {
    $_.Status -eq 'Up' -and
    $_.InterfaceDescription -notlike '*Tunnel*' -and
    $_.InterfaceDescription -notlike '*Miniport*' -and
    $_.InterfaceDescription -notlike '*Loopback*'
  } | Sort-Object { -not (Is-Fast $_) }, InterfaceDescription)

  if ($nics.Count -eq 0) {
    Write-Host '[错误] 没找到任何已插上网线的网卡。'
    Write-Host '建议：检查网线是否插、网卡是否装好，然后重新运行。'
    exit 1
  }
  Write-Host ''
  Write-Host '检测到这些有线网卡（推荐选 2.5G 且已插网线的网卡）'
  for ($i = 0; $i -lt $nics.Count; $i++) {
    $n = $nics[$i]
    $tag = if (Is-Fast $n) { '  <== 推荐' } else { '' }
    $speed = if ($n.LinkSpeed) { $n.LinkSpeed } else { '未知' }
    $mac = if ($n.MacAddress) { ($n.MacAddress -replace '-', ':').ToUpperInvariant() } else { '未知' }
    Write-Host ('  [' + $i + '] ' + $n.InterfaceDescription + '  ' + $speed + $tag)
    Write-Host ('       本机 MAC ' + $mac)
  }
  Write-Host '知道选哪个就填编号；直接回车选第一个（推荐排在最前）。'
  Write-Host '注意：1G 网卡只能用 1400 分片，选 8000 会失败，程序会自动降回来。'
  $pick = Read-Line '请输入网卡编号 [0]'
  if (-not $pick) { $pick = '0' }
  $idx = 0
  if (-not [int]::TryParse($pick, [ref]$idx) -or $idx -lt 0 -or $idx -ge $nics.Count) {
    Write-Host '[输入无效] 编号不在列表里，程序退出，请重新运行。'
    exit 1
  }
  return $nics[$idx]
}

function Ask-PeerMac($peerIpDefault) {
  Write-Host ''
  Write-Host '下面问“对端设备”的 IP 和对方的 MAC。'
  Write-Host '如果两台电脑网线直连且相互 ping 通，会自动读取对方 MAC。'
  for ($i = 0; $i -lt 3; $i++) {
    $v = Read-Line ('请输入对端的 IP；不知道就回车用默认 [' + $peerIpDefault + ']')
    if (-not $v) { $v = $peerIpDefault }
    if (-not (Good-Ip $v)) {
      Write-Host ('[输入无效] IP 格式不对，应类似 ' + $peerIpDefault + '，请重新输入。')
      continue
    }
    Write-Host '正在自动读取对方 MAC，请稍候……'
    $mac = Find-PeerMac $v
    if ($mac) {
      Write-Host ('[成功] 已自动读取对方 MAC：' + $mac)
      $override = Read-Line '如果确认不对可手动改，正确就回车用上面的值'
      if (-not $override) { return $mac, $v }
      $m = Good-Mac $override
      if ($m) { return $m, $v }
      Write-Host '[输入无效] MAC 格式不对，应类似 AA:BB:CC:DD:EE:FF，请重新输入。'
      continue
    }
    Write-Host '[提示] 没自动读取到。可能是对方没开机或没有直连网线。'
    Write-Host '办法：去 对方电脑 -> 控制面板 -> 网卡状态 里看 MAC；或者回车留空，之后用记事本补 target_mac。'
    $manual = Read-Line '手动输入对方 MAC；回车=留空，之后再补'
    if (-not $manual) { return '', $v }
    $m = Good-Mac $manual
    if ($m) { return $m, $v }
    Write-Host '[输入无效] MAC 格式不对，应类似 AA:BB:CC:DD:EE:FF，请重新输入。'
  }
  Write-Host '[提示] 连续输入无效时留空。之后可以用记事本补 config.ini 里的 target_mac。'
  return '', $peerIpDefault
}

function Ask-UdpPeerIp($peerIpDefault) {
  for ($i = 0; $i -lt 3; $i++) {
    $v = Read-Line ('请输入对端 IP；不知道就回车用默认 [' + $peerIpDefault + ']')
    if (-not $v) { $v = $peerIpDefault }
    if (Good-Ip $v) { return $v }
    Write-Host ('[输入无效] IP 格式不对，应类似 ' + $peerIpDefault + '，请重新输入。')
  }
  return $peerIpDefault
}

function Ask-Number($label, $default, $min, $max) {
  for ($i = 0; $i -lt 3; $i++) {
    $v = Read-Line ($label + '；直接回车用默认 [' + $default + ']')
    if (-not $v) { $v = [string]$default }
    $n = 0
    if ([int]::TryParse($v, [ref]$n) -and $n -ge $min -and $n -le $max) { return $n }
    Write-Host ('[输入无效] 请输入 ' + $min + ' 到 ' + $max + ' 的整数，或回车用默认值。')
  }
  Write-Host ('[提示] 连续无效，使用默认值 ' + $default)
  return $default
}

Write-Host '============================================'
Write-Host '         ether_stream 配置向导'
Write-Host '============================================'
Write-Host '全程中文。看不懂的项，直接回车用默认值。'
Write-Host '配置只在本机生效；另一台要重复一次，角色选相反的。'

$role = Ask-Role
$conn = Ask-Connection

$protocol = ''
$port = 4456
$guid = ''
$peerIp = ''
$peerMac = ''
$payload = 0
$jumboOk = $false
$mtu = 0
$speedText = '未用'

if ($conn -eq '1') {
  # 网线直连 ETHER：要选网卡、对端 IP、ARP MAC、按 MTU 决定分片大小。
  $n = Ask-Nic
  $guid = '\Device\NPF_{' + $n.InterfaceGuid.ToString().ToUpperInvariant().Trim('{','}') + '}'
  $gbps = Get-LinkGbps $n
  $mtu  = Get-Mtu $n
  $speedText = if ($n.LinkSpeed) { [string]$n.LinkSpeed } else { '未知' }
  $fast = $gbps -ge 2.5
  $jumboOk = $fast -and ($mtu -ge 8034)
  $payload = if ($jumboOk) { 8000 } else { 1400 }
  $protocol = 'ether'
  if ($role -eq '1') {
    $peerMac, $peerIp = Ask-PeerMac '192.168.1.20'
  } else {
    $peerIp = ''
    $peerMac = ''
  }
  Write-Host ''
  Write-Host '网卡分片大小（1400=普通以太网通用；8000=需 2.5G 且 MTU>=8034 的巨型帧）'
  if ($jumboOk) {
    $hint = '检测到巨型帧条件满足。回车=8000（推荐）；也可输入 1400。'
  } else {
    $hint = '当前不满足巨型帧条件。回车=1400（安全）；输入 8000 会自动降回 1400。'
  }
  $payloadChoice = Read-Line $hint
  if (-not $payloadChoice) { $payloadChoice = [string]$payload }
  if ($payloadChoice -ne '1400' -and $payloadChoice -ne '8000') {
    Write-Host ('[输入无效] 只能填 1400 或 8000；改用安全默认 ' + $payload)
  } else {
    $payload = [int]$payloadChoice
  }
  if ($payload -eq 8000 -and -not $jumboOk) {
    Write-Host ''
    Write-Host '[警告] 已选 8000 分片，但当前条件不满足：'
    if (-not $fast) { Write-Host ('  · 网卡速率 ' + $speedText + '，不足 2.5Gbps') }
    if ($mtu -gt 0 -and $mtu -lt 8034) {
      Write-Host ('  · 当前 MTU=' + $mtu + '，8000 分片对应帧长 8034 字节，会被拆包或丢弃')
    }
    if ($mtu -eq 0) { Write-Host '  · 读不到 MTU，无法确认巨型帧是否生效' }
    Write-Host '  · 后果：发送时 pcap_sendpacket 失败，画面卡顿'
    Write-Host '[自动纠正] 已把分片改回 1400（通用安全值）。'
    Write-Host '如要用 8000：2.5G 直连两端，网卡属性里把 Jumbo Packet 设为 9014，再重新运行本向导。'
    $payload = 1400
  }
} else {
  # WiFi / 路由器 UDP：只问对端 IP，端口固定 4456，分片 1200，不需网卡/MAC/Npcap。
  $protocol = 'udp'
  $payload = 1200
  $peerIp = Ask-UdpPeerIp '192.168.1.10'
  $peerMac = ''
  $port = 4456
  Write-Host ''
  Write-Host '[说明] UDP 模式：不需要 Npcap、不需要管理员。'
  Write-Host ('  端口固定 ' + $port + '，分片上限 ' + $payload + ' 字节（适配 WiFi/路由器 MTU）。')
  Write-Host '  请在两端电脑的防火墙里放行 UDP 端口 ' + $port + '。'
}

Write-Host ''
Write-Host '下面是画面参数，看不懂就全回车用默认值。'
$crop = Ask-Number '裁剪尺寸（正方形边长）' 640 16 4096
$fps  = Ask-Number '每秒帧数' 240 0 1000

Write-Host ''
Write-Host '==================== 配置小结 ===================='
if ($conn -eq '1') {
  Write-Host ('  连接方式：网线直连 ETHER')
  Write-Host ('  网卡：' + $speedText + '    MTU：' + $(if ($mtu -gt 0) { $mtu } else { '未知' }))
  Write-Host ('  巨型帧：' + $(if ($jumboOk) { '满足（2.5G 且 MTU>=8034）' } else { '不满足，已用 1400 分片' }))
} else {
  Write-Host '  连接方式：WiFi / 路由器 UDP'
}
Write-Host ('  协议：' + $protocol + '    端口：' + $port)
Write-Host ('  分片：' + $payload + ' 字节/片')
Write-Host ('  封装：' + $(if ($protocol -eq 'udp') { 'LSTR 分片（OBS 可改 udp_raw=1）' } else { 'LSTR 分片' }))
Write-Host ('  对端 IP：' + $(if ($peerIp) { $peerIp } else { '（接收端不用填）' }))
Write-Host ('  角色：' + $(if ($role -eq '1') { '发送端' } else { '接收端' }))
Write-Host '=================================================='

$text = @"
; ether_stream config - generated by setup
; role=sender 表示这台电脑是发送端，role=receiver 表示接收端（只收画面、不控制别的按钮）
; protocol=ether 走网线直连原始以太网帧；protocol=udp 走 WiFi/路由器 UDP
[App]
role               = $(if ($role -eq '1') { 'sender' } else { 'receiver' })

[Sender]
protocol       = $protocol
port           = $port
adapter_guid   = $guid
target_ip      = $peerIp
target_mac     = $peerMac
crop           = $crop
fps            = $fps
quality        = 100
max_payload    = $payload
udp_raw        = 0

[Receiver]
protocol       = $protocol
listen_port    = $port
adapter_guid   = $guid
crop           = $crop
udp_forward_ip =
udp_forward_port = 0
"@
[System.IO.File]::WriteAllText($ini, $text, [Text.Encoding]::GetEncoding(936))
Write-Host ''
Write-Host '[完成] 配置文件已生成：' $ini
Write-Host ''
Write-Host '接下来怎么做：'
if ($role -eq '1') {
  Write-Host '  这台电脑：回控制面板选 4 开始发送。'
} else {
  Write-Host '  这台电脑：回控制面板选 3 开始接收。'
}
Write-Host '另一端也选同一种连接方式，角色选相反的，再开始。'
