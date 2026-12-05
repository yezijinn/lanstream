$ErrorActionPreference = 'Continue'
[Console]::OutputEncoding = [Text.Encoding]::GetEncoding(936)
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$ini = Join-Path $root 'config.ini'
$pass = 0; $warn = 0; $fail = 0

function Show([string]$level, [string]$msg) {
  Write-Host ('[' + $level + '] ' + $msg)
  if ($level -eq 'PASS') { $script:pass++ }
  elseif ($level -eq 'WARN') { $script:warn++ }
  elseif ($level -eq 'FAIL') { $script:fail++ }
}

function Pause-BeforeExit {
  Write-Host '按任意键关闭窗口...'
  try { [void][System.Console]::ReadKey($true) }
  catch {
    try { [void](Read-Host) } catch {}
  }
}

function Read-Ini([string]$path) {
  $cfg = @{}
  if (-not (Test-Path -LiteralPath $path)) { return $cfg }
  $section = ''
  foreach ($line in (Get-Content -LiteralPath $path -Encoding Default)) {
    if ($line -match '^\s*\[([^\]]+)\]') { $section = $matches[1].Trim(); continue }
    if ($line -match '^\s*([^=;]+?)\s*=\s*(.*)$') {
      $cfg[$section + '.' + $matches[1].Trim().ToLowerInvariant()] = $matches[2].Trim()
    }
  }
  return $cfg
}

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
  try {
    $ifs = @(Get-NetIPInterface -InterfaceIndex $n.InterfaceIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue)
    foreach ($if in $ifs) { if ($if.NlMtu -gt $best) { $best = [int]$if.NlMtu } }
  } catch {}
  return $best
}

function Is-Udp($proto) { return ($proto -eq 'udp') }

function Get-UdpPortUser($port) {
  # 返回占用该 UDP 端口的进程描述；空表示未占用/读不到。
  $result = @()
  try {
    $conns = @(Get-NetUDPEndpoint -LocalPort $port -ErrorAction SilentlyContinue)
    foreach ($c in $conns) {
      $p = Get-Process -Id $c.OwningProcess -ErrorAction SilentlyContinue
      if ($p) { $result += ($p.ProcessName + '(PID=' + $c.OwningProcess + ')') }
    }
  } catch {}
  return ($result -join ', ')
}

Write-Host '============================================'
Write-Host '         ether_stream 启动前体检'
Write-Host '============================================'
Write-Host '本工具只检查、不修改。每项后面写明了“下一步”。'
Write-Host ''

if (-not (Test-Path -LiteralPath $ini)) {
  Show 'FAIL' '配置文件不存在 config.ini。下一步：回控制面板选 1 配置向导生成。'
  Show 'WARN' '以下检查按默认设置继续。'
  Write-Host ''
  Write-Host "体检结束：通过 $pass 项，提醒 $warn 项，失败 $fail 项。"
  Pause-BeforeExit
  exit 0
}
$cfg = Read-Ini $ini
$role = $cfg['app.role']
$protocol = $cfg['sender.protocol']
if (-not $protocol) { $protocol = 'ether' }
$udp = Is-Udp $protocol
$protoText = if ($udp) { 'UDP（WiFi/路由器）' } else { 'ETHER（网线直连）' }

# 1. 管理员权限：仅 ETHER 需要
$admin = $false
try { $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator) } catch {}
if ($udp) {
  if ($admin) { Show 'PASS' '当前有管理员权限（UDP 模式其实不需要）。' }
  else { Show 'PASS' 'UDP 模式不需要管理员权限，当前权限可用。' }
} else {
  if ($admin) { Show 'PASS' '管理员权限：已具备（ETHER 抓原始帧需要）。' }
  else { Show 'FAIL' '管理员权限：没有。下一步：关闭本窗口，右键 控制面板.bat → 以管理员身份运行。ETHER 必须管理员；UDP 模式不需要。' }
}

# 2. Npcap：仅 ETHER 需要；UDP 不应要求
$sys = Join-Path $env:WINDIR 'System32\wpcap.dll'
$dllOk = Test-Path -LiteralPath $sys
$svc = Get-Service -Name 'npcap' -ErrorAction SilentlyContinue
$svcOk = $null -ne $svc -and $svc.Status -eq 'Running'
if ($udp) {
  if ($dllOk -and $svcOk) { Show 'PASS' 'Npcap 已安装且服务在运行（UDP 模式不依赖它，忽略即可）。' }
  else { Show 'PASS' 'UDP 模式不需要 Npcap；未安装也能正常接收发送。' }
} else {
  if ($dllOk -and $svcOk) { Show 'PASS' 'Npcap：wpcap.dll 存在，服务在运行。' }
  elseif ($dllOk) { Show 'WARN' 'Npcap：wpcap.dll 存在，但服务未运行。下一步：在服务里启动 Npcap Packet Driver，或以管理员重装 Npcap。' }
  else { Show 'FAIL' 'Npcap：缺少 wpcap.dll。下一步：安装 Npcap（一路默认即可，需管理员，重启电脑）。ETHER 必须用它抓原始帧；UDP 模式不需要。' }
}

# 3. 协议 / 端口 / 两端一致性
Show 'PASS' ('协议：' + $protoText + '（protocol=' + $protocol + '，两端必须选同一种）。')
$senderPort = $cfg['sender.port']
$rxPort = $cfg['receiver.listen_port']
if (-not $senderPort) { $senderPort = '4456' }
if (-not $rxPort) { $rxPort = '4456' }
if ($udp) {
  Show 'PASS' ('UDP 端口：发送 ' + $senderPort + ' / 接收 ' + $rxPort + '。下一步：确认另一端配置里也是同一端口。')
  $occupied = Get-UdpPortUser ([int]$rxPort)
  if ($occupied) {
    Show 'FAIL' ('UDP 端口 ' + $rxPort + ' 已被占用（' + $occupied + '）。下一步：关掉占用程序，或回控制面板选 1 把两端端口改成同一个未占用值。接收端启动会报 WSA 错误 10048/10013。')
  } else {
    Show 'PASS' ('UDP 端口 ' + $rxPort + ' 未被占用。')
  }
  Show 'WARN' ('UDP 防火墙：需在发送端【出站】和接收端【入站】放行 UDP 端口 ' + $senderPort + '。下一步：Windows 安全中心 → 防火墙 → 高级设置 → 新建规则 → UDP ' + $senderPort + '。两端都要放行，否则收不到画面。')
} else {
  if ($senderPort -eq '4456' -and $rxPort -eq '4456') {
    Show 'WARN' 'ETHER 模式不使用 UDP 端口 4456 传画面；若看到配置里的 port=4456，那是给 UDP 模式预留的，可忽略。'
  }
}

# 4. WiFi 下走 ETHER 的告警
if (-not $udp) {
  $wlans = @(Get-NetAdapter -ErrorAction SilentlyContinue | Where-Object { $_.InterfaceDescription -match 'Wireless|Wi-?Fi|802\.11|WLAN' })
  if ($wlans.Count -gt 0) {
    Show 'WARN' ('检测到无线网卡（' + ($wlans[0].InterfaceDescription) + '）。ETHER 走原始以太网帧，WiFi 无法发 0x88B5 自定义帧。下一步：改用网线直连，或回控制面板选 1 配置向导选【2 WiFi/路由器 UDP】。')
  }
}

# 5. 角色
if ($role -eq 'sender' -or $role -eq 'receiver') {
  Show 'PASS' ('角色：' + $(if ($role -eq 'sender') { '发送端（sender）' } else { '接收端（receiver）' }) + '。下一步：另一端必须选相反角色。')
} else {
  Show 'WARN' '角色：config.ini 里没有 [App] role。下一步：回控制面板选 1 配置向导设置，菜单会按角色简化。'
}

$guid = $cfg['sender.adapter_guid']
$payload = 0
[int]::TryParse($cfg['sender.max_payload'], [ref]$payload) | Out-Null
$targetIp = $cfg['sender.target_ip']
$targetMac = $cfg['sender.target_mac']

# 6. 网卡：UDP 不需要
$n = $null
if ($udp) {
  Show 'PASS' 'UDP 模式不需要网卡 GUID / 对端 MAC，也不要求 monster 帧。'
} else {
  $nics = @(Get-NetAdapter -ErrorAction SilentlyContinue)
  foreach ($a in $nics) {
    $g = '\Device\NPF_{' + $a.InterfaceGuid.ToString().ToUpperInvariant().Trim('{','}') + '}'
    if ($guid -and $g -eq $guid.Trim().ToUpperInvariant()) { $n = $a; break }
  }
  if ($null -eq $n) {
    Show 'FAIL' '网卡：config.ini 里 adapter_guid 找不到对应网卡。下一步：回控制面板选 2 查看网卡，重新选正确的；或选 1 配置向导重配（GUID 必须唯一）。'
  } else {
    Show 'PASS' ('网卡：已找到 ' + $n.InterfaceDescription + '。')
  }
}

# 7. 分片 / MTU
if ($udp) {
  if ($payload -le 0) {
    Show 'WARN' '分片大小 max_payload 未设置。下一步：回控制面板选 1 配置向导，选 UDP 重生成 1200 分片。'
  } elseif ($payload -le 1200) {
    Show 'PASS' ('分片：max_payload=' + $payload + '（UDP 单包约 ' + ($payload + 20) + ' 字节，适合 WiFi/路由器）。')
  } else {
    $frame = $payload + 20
    Show 'WARN' ('分片：max_payload=' + $payload + '（UDP 单包约 ' + $frame + ' 字节）。下一步：超过 1200 在 WiFi/路由器容易被拆包丢弃，回控制面板选 1 配置向导选【2 WiFi/路由器 UDP】重配 1200。')
  }
} elseif ($null -ne $n) {
  $gbps = Get-LinkGbps $n
  $mtu = Get-Mtu $n
  $frame = $payload + 34
  if ($payload -le 0) {
    Show 'WARN' '分片大小 max_payload 未设置。下一步：回控制面板选 1 配置向导配置。'
  } elseif ($payload -le 1400) {
    Show 'PASS' ('分片：max_payload=' + $payload + '（通用小分片，适合 1G 及以下网线）。')
  } elseif ($gbps -ge 2.5 -and $mtu -ge $frame) {
    Show 'PASS' ('分片：max_payload=' + $payload + '，网卡 ' + $gbps + 'Gbps、MTU=' + $mtu + '，巨型帧条件满足。')
  } else {
    Show 'FAIL' ('分片：max_payload=' + $payload + ' 需要 2.5G 网卡且 MTU≥' + $frame + '。当前速率=' + $(if ($gbps -gt 0) { "$gbps Gbps" } else { '未知' }) + '，MTU=' + $(if ($mtu -gt 0) { $mtu } else { '读不到' }) + '。下一步：回控制面板选 1 配置向导，会自动降到安全的 1400 分片。帧长=分片+34 字节，超 MTU 会被拆包丢弃。')
  }
}

# 8. 对端连通性：UDP 只需 IP；ETHER 还需 MAC
if (($role -eq 'sender' -or -not $role)) {
  if ($targetIp) {
    $pingOk = $false
    try { $pingOk = (Test-Connection -ComputerName $targetIp -Count 1 -Quiet -ErrorAction SilentlyContinue) } catch {}
    if ($pingOk) { Show 'PASS' ('对端 IP：' + $targetIp + ' 可以 ping 通。') }
    else { Show 'WARN' ('对端 IP：' + $targetIp + ' ping 不通。下一步：确认对方已开机、网线/WiFi 连同一个网络；回控制面板选 1 重配对端 IP。') }
    if ($udp) {
      Show 'PASS' ('UDP 只需对端 IP ' + $targetIp + '，不需要 MAC。下一步：确认对方监听 UDP 端口 ' + $senderPort + '。')
    } elseif ($targetMac -match '^([0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}$') {
      $arpMac = ''
      try {
        $arp = & arp -a $targetIp 2>$null
        foreach ($l in $arp) { if ($l -match ([regex]::Escape($targetIp)) -and $l -match '([0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}') { $arpMac = $matches[0].Replace('-', ':'); break } }
      } catch {}
      if (-not $arpMac) { Show 'WARN' ('对端 MAC：ARP 表查不到 ' + $targetIp + ' 的 MAC。下一步：先 ping 通对端，再回控制面板选 1 重配。') }
      elseif ($arpMac.ToUpperInvariant() -eq $targetMac.ToUpperInvariant()) {
        Show 'PASS' ('对端 MAC：ARP 查到 ' + $arpMac + '，与配置一致。')
      } else {
        Show 'WARN' ('对端 MAC：配置写的是 ' + $targetMac + '，ARP 查到 ' + $arpMac + '，可能不一致。下一步：确认对方网卡没换，必要时回控制面板选 1 重配。')
      }
    } else {
      Show 'WARN' '对端 MAC：config.ini 里 target_mac 为空或格式不对。ETHER 会尝试 ARP 自动获取，但可能失败。下一步：回控制面板选 1 重配对端 IP/MAC。'
    }
  } elseif ($role -eq 'sender') {
    Show 'WARN' '对端 IP：config.ini 里 target_ip 为空。下一步：回控制面板选 1 配置向导填对端 IP（UDP 必填，ETHER 建议填）。'
  }
}

# 9. 通用提醒
Show 'WARN' '游戏全屏/独占模式只能抓到屏幕截图。下一步：Win+Ctrl+Shift+C 确认前台全屏窗口；Alt+Enter 转无边框窗口再试；或换用摄像头采集。'
Show 'WARN' '发送端自检：看发送日志“使用监测工具：对端 MAC”“裁剪/帧率/画质/分片”是否正确；持续 FPS=0 且 pcap_sendpacket 失败，多半是 MAC/巨型帧没配对。下一步：回控制面板选 1 重配。'

Write-Host ''
Write-Host '============================================'
Write-Host "体检结束：通过 $pass 项，提醒 $warn 项，失败 $fail 项。"
if ($fail -gt 0) {
  Write-Host '有失败项：请按上面每条 [FAIL] 的“下一步”处理完，再开启发送端/接收端。'
} else {
  Write-Host '没有失败项：可以先开接收端，再开发送端；画面应即刻出现。'
}
Write-Host '按任意键关闭窗口...'
Pause-BeforeExit
