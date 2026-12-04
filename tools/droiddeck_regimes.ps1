# DroidDeck log -> 10 s windows tagged by regime, plus a per-regime summary.
# Usage: powershell -File tools/droiddeck_regimes.ps1 <logcat.txt> <out_prefix>
# Needs DroidDeck's [stats]/[perf]/[probe]/[pacing] 10 s lines and the skin throttlingStatus line. Windows with a regime
# change inside (mixed), the menu (game > 65 fps or no ticks) and FG off are left out of the summary, so
# an A/B compares the same FG, scaling, pacer, refresh and heat class. See docs/PRESENTER_AUDIT_FROM_PACER_2026-12-04.md.
param([string]$Log, [string]$Out)

$state = @{ fg = 'off'; scale = 'SGSR'; pacer = 'off'; heat = 'NONE' }
$events = New-Object System.Collections.ArrayList   # time strings of regime changes
$wins = New-Object System.Collections.ArrayList
$cur = @{}

function Sec([string]$t) { $p = $t.Split(':'); [int]$p[0] * 3600 + [int]$p[1] * 60 + [double]$p[2] }

foreach ($l in [System.IO.File]::ReadLines($Log)) {
  if ($l.Length -lt 20) { continue }
  $t = $l.Substring(6, 12)
  if ($l -match 'ZeroFG pacer (on|off):') { $state.pacer = $matches[1]; [void]$events.Add((Sec $t)); continue }
  if ($l -match 'FrameGen: frame generation: Mode\(engine=(\w+), multiplier=(\d)') {
    $n = if ($matches[1] -eq 'off') { 'off' } else { "$($matches[1]) x$($matches[2])" }
    if ($n -ne $state.fg) { $state.fg = $n; [void]$events.Add((Sec $t)) }; continue }
  # The menu's Linear is native mode 0, which the effects log names "None".
  if ($l -match '\[effects\] all off: scaling=(\w+)') { $n = if ($matches[1] -eq 'None') { 'Linear' } else { $matches[1] }; if ($state.scale -ne $n) { $state.scale = $n; [void]$events.Add((Sec $t)) }; continue }
  if ($l -match '\[effects\] scaling=(\w+)') { if ($state.scale -ne $matches[1]) { $state.scale = $matches[1]; [void]$events.Add((Sec $t)) }; continue }
  if ($l -match 'sensor name skin value ([\d.]+) throttlingStatus (\w+)') { $state.heat = $matches[2]; continue }
  if ($l -notmatch 'DroidDeckWayland: \[(stats|perf|probe|pacing)\] last 10 s') { continue }
  $kind = $matches[1]
  if ($kind -eq 'stats') {
    $cur = @{ t = $l.Substring(6, 8); end = (Sec $t); fg = $state.fg; scale = $state.scale; pacer = $state.pacer; heat = $state.heat }
    if ($l -match '\((\d+\.\d) fps\)') { $cur.shown = [double]$matches[1] }
    if ($l -match '(\d+) GPU frames from games') { $cur.game = [int]$matches[1] / 10 }
    if ($l -match '(\d+) generated frames') { $cur.genmade = [int]$matches[1] / 10 } else { $cur.genmade = 0 }
  } elseif ($kind -eq 'perf' -and $cur.Count) {
    if ($l -match ': (\d+) ticks') { $cur.ticks = [int]$matches[1] }
    if ($l -match 'render_scene ([\d.]+)/([\d.]+)') { $cur.rs50 = [double]$matches[1]; $cur.rsmax = [double]$matches[2] }
    if ($l -match 'fence wait ([\d.]+)/([\d.]+)') { $cur.fw50 = [double]$matches[1]; $cur.fwmax = [double]$matches[2] }
    if ($l -match 'release ([\d.]+)/([\d.]+) ms \(\d+, (\d+) held') { $cur.rel50 = [double]$matches[1] }
  } elseif ($kind -eq 'probe' -and $cur.Count) {
    if ($l -match '\(([\d.]+) real \+ ([\d.]+) generated') { $cur.preal = [double]$matches[1]; $cur.pgen = [double]$matches[2] }
    if ($l -match 'real age p50/p95/p99 ([\d.]+)/([\d.]+)/([\d.]+)') { $cur.age50 = [double]$matches[1]; $cur.age95 = [double]$matches[2] }
    if ($l -match 'interval p50/p95/p99 ([\d.]+)/([\d.]+)/([\d.]+)') { $cur.int95 = [double]$matches[2]; $cur.int99 = [double]$matches[3] }
    if ($l -match 'motion error p95/p99 ([\d.]+)/([\d.]+)') { $cur.mot95 = [double]$matches[1] }
    if ($l -match '(\d+) of (\d+) off their timed') { $cur.offpct = if ([int]$matches[2]) { 100 * [int]$matches[1] / [int]$matches[2] } else { 0 } }
    if ($l -match '(\d+) timed by the pacer') { $cur.paced = [int]$matches[1] }
    if ($l -match 'shown minus timed p5/p50/p95 ([-\d.]+)/([-\d.]+)/([-\d.]+)') { $cur.shift50 = [double]$matches[2]; $cur.shift95 = [double]$matches[3] }
  } elseif ($kind -eq 'pacing' -and $cur.Count) {
    if ($l -match 'tick reaches compositor ([\d.]+)/([\d.]+) ms late') { $cur.tick50 = [double]$matches[1] }
    $start = $cur.end - 10
    $cur.mixed = @($events | Where-Object { $_ -gt $start -and $_ -le $cur.end }).Count -gt 0
    $cur.hz = if ($cur.ticks -ge 800) { 120 } elseif ($cur.ticks -ge 400) { 60 } else { 0 }
    $cur.menu = ($cur.game -gt 65) -or ($cur.hz -eq 0)
    [void]$wins.Add([pscustomobject]$cur); $cur = @{}
  }
}

$cols = 't','fg','scale','pacer','heat','hz','mixed','menu','game','shown','genmade','preal','pgen','age50','age95','int95','int99','mot95','offpct','shift50','shift95','paced','rs50','rsmax','fw50','fwmax','rel50','tick50','ticks'
$wins | Select-Object $cols | Export-Csv -NoTypeInformation "$Out`_windows.csv"

function Med($a) { $s = @($a | Where-Object { $_ -ne $null } | Sort-Object); if (!$s.Count) { return '' }; $m = $s[[int][Math]::Floor(($s.Count - 1) / 2)]; '{0:0.#}' -f $m }
$heatClass = { param($h) if ($h -eq 'SEVERE') { 'SEVERE' } elseif ($h -eq 'NONE') { 'cool' } else { 'warm' } }
$clean = $wins | Where-Object { -not $_.mixed -and -not $_.menu -and $_.fg -ne 'off' }
$md = @('| regime (FG, scaling, pacer, Hz, heat) | win | game fps | made gen/s | shown real+gen | gen/real shown | age p50/p95 | interval p95/p99 | motion p95 | off timed % | shown-timed p50/p95 | render_scene p50/max | fence p50/max | release p50 |', '|---|---|---|---|---|---|---|---|---|---|---|---|---|---|')
$clean | Group-Object { '{0}, {1}, pacer {2}, {3} Hz, {4}' -f $_.fg, $_.scale, $_.pacer, $_.hz, (& $heatClass $_.heat) } | Sort-Object Name | ForEach-Object {
  $g = $_.Group
  $ratio = @($g | ForEach-Object { if ($_.preal) { $_.pgen / $_.preal } })
  $md += '| {0} | {1} | {2} | {3} | {4}+{5} | {6} | {7}/{8} | {9}/{10} | {11} | {12} | {18}/{19} | {13}/{14} | {15}/{16} | {17} |' -f $_.Name, $g.Count,
    (Med $g.game), (Med $g.genmade), (Med $g.preal), (Med $g.pgen), (Med $ratio), (Med $g.age50), (Med $g.age95), (Med $g.int95), (Med $g.int99),
    (Med $g.mot95), (Med $g.offpct), (Med $g.rs50), (Med $g.rsmax), (Med $g.fw50), (Med $g.fwmax), (Med $g.rel50), (Med $g.shift50), (Med $g.shift95)
}
$md | Set-Content -Encoding utf8 "$Out`_regimes.md"
$md
"windows: $($wins.Count) total, $(@($clean).Count) clean"
