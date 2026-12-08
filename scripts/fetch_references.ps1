# Re-creates references/ at the commits pinned in docs/SOURCE_REFERENCES.md.
$ErrorActionPreference = 'Stop'
$root = Join-Path $PSScriptRoot '..\references'
New-Item -ItemType Directory -Force $root | Out-Null
$repos = @(
  @('cod4-decomp','https://github.com/jeiang/cod4-decomp.git','c468876d0a4698ab0921450dbdf9412a666b6b9c'),
  @('DarkSoulsPS2','https://github.com/nekomancer01/DarkSoulsPS2.git','f05900601bb9178f6e021b06d6030e9a07366920'),
  @('CoD4x_Client_pub','https://github.com/callofduty4x/CoD4x_Client_pub.git','17182c7bf04b859dea5c0db4acdb0b83c28d6dd2'),
  @('CoD4x_Server','https://github.com/callofduty4x/CoD4x_Server.git','0223d6f330521abfd88690c46117fa9b7185b439')
)
foreach ($r in $repos) {
  $d = Join-Path $root $r[0]
  if (-not (Test-Path $d)) { git clone $r[1] $d }
  git -C $d fetch origin $r[2] 2>$null
  git -C $d checkout --detach $r[2]
}
