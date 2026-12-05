$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.Encoding]::GetEncoding(936)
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
# 过滤与排序须与配置向导 Ask-Nic 完全一致，序号才能一一对应。
$nics = @(Get-NetAdapter | Where-Object {
    $_.Status -eq 'Up' -and
    $_.InterfaceDescription -notlike '*Tunnel*' -and
    $_.InterfaceDescription -notlike '*Miniport*' -and
    $_.InterfaceDescription -notlike '*Loopback*'
  } | Sort-Object { -not (Is-Fast $_) }, InterfaceDescription)
if ($nics.Count -eq 0) {
  Write-Host '[错误] 没找到任何已插好网线的网卡。'
  Write-Host '请检查：网线是否插好、网卡驱动是否装好，然后重做配置。'
  exit 1
}
Write-Host '这台电脑要做什么：找到插着 2.5G 网线的那张网卡，记住下面的【序号】。'
Write-Host '下面的序号和配置向导里的序号一致。配置时输入同一个数字即可。'
Write-Host ''
for ($i = 0; $i -lt $nics.Count; $i++) {
  $n = $nics[$i]
  $guid = '\Device\NPF_{' + $n.InterfaceGuid.ToString().ToUpperInvariant().Trim('{','}') + '}'
  $tag = if (Is-Fast $n) { '  <== 推荐' } else { '' }
  $speed = if ($n.LinkSpeed) { $n.LinkSpeed } else { '未知' }
  Write-Host ('[' + $i + '] ' + $n.InterfaceDescription + '  ' + $speed + $tag)
  Write-Host ('      状态   : ' + $n.Status + '（已连接）')
  $mac = if ($n.MacAddress) { ($n.MacAddress -replace '-', ':').ToUpperInvariant() } else { '未知' }
  Write-Host ('      本机 MAC: ' + $mac)
  Write-Host ('      网卡编号: ' + $guid)
  Write-Host ''
}
Write-Host '说明：只列出已插好网线（Up）的网卡。带【推荐】的是 2.5G 或更快。'
Write-Host '「网卡编号」对应 config.ini 的 adapter_guid，向导会自动填，不用手改。'
